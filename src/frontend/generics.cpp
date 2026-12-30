#include "frontend/generics.h"

#include <unordered_set>
#include <utility>

namespace nife {

namespace {

using ProvenanceContext = std::unordered_map<std::string, BoundProvenance>;

std::string qualifyName(const std::string& ns, const std::string& name) {
    return ns.empty() ? name : ns + "." + name;
}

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
        bool present = false;
        for (const int existing : into.interfaces) {
            if (existing == id) {
                present = true;
                break;
            }
        }
        if (!present) into.interfaces.push_back(id);
    }
    if (add.typeArgs.size() > into.typeArgs.size()) into.typeArgs.resize(add.typeArgs.size());
    for (std::size_t i = 0; i < add.typeArgs.size(); ++i) {
        mergeProvenance(into.typeArgs[i], add.typeArgs[i]);
    }
}

ProvenanceContext collectBoundContext(const std::vector<TypeParam>& params) {
    ProvenanceContext out;
    for (const auto& param : params) {
        BoundProvenance origin;
        for (const auto& bound : param.bounds) {
            if (bound.interfaceId >= 0) origin.interfaces.push_back(bound.interfaceId);
        }
        if (!origin.interfaces.empty()) origin.hasOrigin = true;
        out[param.name] = std::move(origin);
    }
    return out;
}

ProvenanceContext collectCombinedBoundContext(const std::vector<TypeParam>* ownerTypeParams,
                                              const std::vector<TypeParam>& methodTypeParams) {
    ProvenanceContext out;
    if (ownerTypeParams) out = collectBoundContext(*ownerTypeParams);
    ProvenanceContext method = collectBoundContext(methodTypeParams);
    for (auto& entry : method) out[entry.first] = std::move(entry.second);
    return out;
}

BoundProvenance provenanceForTemplateType(const Type& type, const ProvenanceContext& bounds) {
    if (type.isConstParam() || type.isConstInt()) return BoundProvenance{};
    if (type.isTypeParam()) {
        const auto it = bounds.find(type.name);
        if (it == bounds.end()) return BoundProvenance{};
        return it->second;
    }
    BoundProvenance provenance;
    if (type.typeArgs.empty()) return provenance;
    provenance.typeArgs.resize(type.typeArgs.size());
    bool any = false;
    for (std::size_t i = 0; i < type.typeArgs.size(); ++i) {
        provenance.typeArgs[i] = provenanceForTemplateType(type.typeArgs[i], bounds);
        if (provenanceHasInfo(provenance.typeArgs[i])) any = true;
    }
    if (!any) provenance.typeArgs.clear();
    return provenance;
}

std::unique_ptr<Pattern> clonePattern(const Pattern& src,
                                      const std::unordered_map<std::string, Type>& bindings,
                                      const ProvenanceContext& boundMap) {
    auto out = std::make_unique<Pattern>();
    out->kind = src.kind;
    out->name = src.name;
    out->isMutable = src.isMutable;
    out->loc = src.loc;
    out->path = src.path;
    out->hasBindingList = src.hasBindingList;
    out->malformed = src.malformed;
    out->hasTypeAscription = src.hasTypeAscription;
    out->ascriptionLoc = src.ascriptionLoc;
    out->ascriptionType = substituteTypeParams(src.ascriptionType, bindings);
    out->hasExplicitTypeArgs = src.hasExplicitTypeArgs;
    out->literalIsBool = src.literalIsBool;
    out->literalIsString = src.literalIsString;
    out->literalNegated = src.literalNegated;
    out->literalOverflow = src.literalOverflow;
    out->literalValue = src.literalValue;
    out->literalBits = src.literalBits;
    out->literalText = src.literalText;
    out->literalIsRange = src.literalIsRange;
    out->rangeOpenStart = src.rangeOpenStart;
    out->rangeOpenEnd = src.rangeOpenEnd;
    out->rangeInclusive = src.rangeInclusive;
    out->rangeEndNegated = src.rangeEndNegated;
    out->rangeEndOverflow = src.rangeEndOverflow;
    out->rangeEndValue = src.rangeEndValue;
    out->rangeEndBits = src.rangeEndBits;
    out->rangeStartPath = src.rangeStartPath;
    out->rangeEndPath = src.rangeEndPath;
    for (const auto& arg : src.typeArgs) {
        out->typeArgs.push_back(substituteTypeParams(arg, bindings));
        out->provenance.typeArgs.push_back(provenanceForTemplateType(arg, boundMap));
    }
    mergeProvenance(out->provenance, src.provenance);
    for (const auto& child : src.subpatterns)
        out->subpatterns.push_back(clonePattern(*child, bindings, boundMap));
    for (const auto& field : src.fields) {
        PatternField copy;
        copy.name = field.name;
        copy.loc = field.loc;
        copy.shorthand = field.shorthand;
        copy.pattern = clonePattern(*field.pattern, bindings, boundMap);
        out->fields.push_back(std::move(copy));
    }
    for (const auto& alt : src.alternatives)
        out->alternatives.push_back(clonePattern(*alt, bindings, boundMap));
    out->bindings.reserve(src.bindings.size());
    for (const auto& binding : src.bindings) {
        PatternBinding copy;
        copy.name = binding.name;
        copy.loc = binding.loc;
        copy.isMutable = binding.isMutable;
        copy.hasTypeAscription = binding.hasTypeAscription;
        copy.ascriptionLoc = binding.ascriptionLoc;
        copy.ascriptionType = substituteTypeParams(binding.ascriptionType, bindings);
        copy.provenance = binding.provenance;
        out->bindings.push_back(std::move(copy));
    }
    return out;
}

std::unique_ptr<Stmt> cloneStmt(const Stmt& src,
                                const std::unordered_map<std::string, Type>& bindings,
                                const ProvenanceContext& boundMap,
                                std::unordered_set<std::string> shadowed = {});

void collectPatternBindingNames(const Pattern& pattern,
                                std::unordered_set<std::string>& names) {
    if (pattern.kind == Pattern::Kind::Binding && !pattern.name.empty() &&
        pattern.name != "_") {
        names.insert(pattern.name);
    }
    for (const auto& binding : pattern.bindings) {
        if (!binding.name.empty() && binding.name != "_") names.insert(binding.name);
    }
    for (const auto& alt : pattern.alternatives) {
        if (alt) collectPatternBindingNames(*alt, names);
    }
    for (const auto& child : pattern.subpatterns) {
        if (child) collectPatternBindingNames(*child, names);
    }
    for (const auto& field : pattern.fields) {
        if (field.pattern) collectPatternBindingNames(*field.pattern, names);
    }
}

std::unique_ptr<Expr> makeConstIntExpr(SourceLoc loc, std::int64_t value) {
    auto out = std::make_unique<Expr>();
    out->loc = loc;
    out->constant = true;
    out->type = Type::Error;
    if (value < 0) {
        out->kind = Expr::Kind::Unary;
        out->op = TokenKind::Minus;
        auto magnitude = std::make_unique<Expr>();
        magnitude->loc = loc;
        magnitude->kind = Expr::Kind::IntLit;
        magnitude->type = Type::Error;
        magnitude->intValue = static_cast<std::uint64_t>(-(value + 1)) + 1ULL;
        out->a = std::move(magnitude);
    } else {
        out->kind = Expr::Kind::IntLit;
        out->intValue = static_cast<std::uint64_t>(value);
    }
    return out;
}

std::unique_ptr<Expr> cloneExpr(const Expr& src,
                                const std::unordered_map<std::string, Type>& bindings,
                                const ProvenanceContext& boundMap,
                                const std::unordered_set<std::string>* shadowed = nullptr) {
    if (src.kind == Expr::Kind::Var &&
        !(shadowed && shadowed->contains(src.name))) {
        const auto it = bindings.find(src.name);
        if (it != bindings.end() && it->second.isConstInt()) {
            return makeConstIntExpr(src.loc, it->second.constValue);
        }
    }
    auto out = std::make_unique<Expr>();
    out->kind = src.kind;
    out->loc = src.loc;
    out->type = Type::Error;
    out->castType = substituteTypeParams(src.castType, bindings);
    out->mode = src.mode;
    out->indirect = false;
    out->take = false;
    out->constant = src.constant;
    out->rvalueReceiver = src.rvalueReceiver;
    out->builtin.clear();
    out->intValue = src.intValue;
    out->intOverflow = src.intOverflow;
    out->boolValue = src.boolValue;
    out->op = src.op;
    out->name = src.name;
    if (src.a) out->a = cloneExpr(*src.a, bindings, boundMap, shadowed);
    if (src.b) out->b = cloneExpr(*src.b, bindings, boundMap, shadowed);
    if (src.c) out->c = cloneExpr(*src.c, bindings, boundMap, shadowed);
    if (src.arrayCountExpr) {
        out->arrayCountExpr = std::shared_ptr<Expr>(
            cloneExpr(*src.arrayCountExpr, bindings, boundMap, shadowed).release());
    }
    out->args.reserve(src.args.size());
    for (const auto& arg : src.args) {
        if (arg) out->args.push_back(cloneExpr(*arg, bindings, boundMap, shadowed));
    }
    out->typeArgs.reserve(src.typeArgs.size());
    for (const auto& arg : src.typeArgs) {
        out->typeArgs.push_back(substituteTypeParams(arg, bindings));
    }
    out->hasExplicitTypeArgs = src.hasExplicitTypeArgs;
    out->symbol = -1;
    out->equalityBindings.clear();
    out->field = -1;
    out->enumId = -1;
    out->variant = -1;
    out->discriminant = 0;
    out->tryIsResult = false;
    out->interfaceId = -1;
    out->provenance = src.provenance;
    out->matchArms.reserve(src.matchArms.size());
    for (const auto& arm : src.matchArms) {
        MatchExprArm copy;
        std::unordered_set<std::string> armShadow =
            shadowed ? *shadowed : std::unordered_set<std::string>{};
        for (const auto& pattern : arm.patterns) {
            collectPatternBindingNames(pattern, armShadow);
        }
        for (const auto& pattern : arm.patterns)
            copy.patterns.push_back(std::move(*clonePattern(pattern, bindings, boundMap)));
        if (arm.guard) copy.guard = cloneExpr(*arm.guard, bindings, boundMap, &armShadow);
        if (arm.body) copy.body = cloneExpr(*arm.body, bindings, boundMap, &armShadow);
        copy.isElse = arm.isElse;
        copy.loc = arm.loc;
        out->matchArms.push_back(std::move(copy));
    }
    out->params.reserve(src.params.size());
    for (const auto& param : src.params) {
        Param copy = param;
        copy.type = substituteTypeParams(param.type, bindings);
        copy.slot = -1;
        copy.provenance = provenanceForTemplateType(param.type, boundMap);
        out->params.push_back(std::move(copy));
    }
    {
        std::unordered_set<std::string> closureShadow =
            shadowed ? *shadowed : std::unordered_set<std::string>{};
        for (const auto& param : src.params) {
            if (!param.name.empty() && param.name != "<error>") {
                closureShadow.insert(param.name);
            }
        }
        if (src.fnBody) out->fnBody = cloneStmt(*src.fnBody, bindings, boundMap, closureShadow);
    }
    out->exhaustive = false;
    out->envOffset = src.envOffset;
    out->captures.reserve(src.captures.size());
    for (const auto& capture : src.captures) {
        ClosureCapture copy = capture;
        copy.type = substituteTypeParams(capture.type, bindings);
        copy.envOffset = 0;
        copy.indirect = false;
        out->captures.push_back(std::move(copy));
    }
    out->envSlot = -1;
    out->envSize = 0;
    out->delegateFrameEnv = false;
    out->delegateInParam = false;
    return out;
}

std::unique_ptr<Stmt> cloneStmt(const Stmt& src,
                                const std::unordered_map<std::string, Type>& bindings,
                                const ProvenanceContext& boundMap,
                                std::unordered_set<std::string> shadowed) {
    auto out = std::make_unique<Stmt>();
    out->kind = src.kind;
    out->loc = src.loc;
    out->mode = src.mode;
    out->isMut = src.isMut;
    out->unsafeBlock = src.unsafeBlock;
    out->exhaustive = false;
    out->declaredType = substituteTypeParams(src.declaredType, bindings);
    out->provenance = provenanceForTemplateType(src.declaredType, boundMap);
    mergeProvenance(out->provenance, src.provenance);
    out->name = src.name;
    out->localSlot = -1;
    if (src.kind == Stmt::Kind::Block) {
        auto scope = shadowed;
        out->stmts.reserve(src.stmts.size());
        for (const auto& stmt : src.stmts) {
            if (!stmt) continue;
            out->stmts.push_back(cloneStmt(*stmt, bindings, boundMap, scope));
            if ((stmt->kind == Stmt::Kind::VarDecl ||
                 stmt->kind == Stmt::Kind::ConstDecl ||
                 stmt->kind == Stmt::Kind::ViewDecl) &&
                !stmt->name.empty() && stmt->name != "<error>") {
                scope.insert(stmt->name);
            }
        }
        return out;
    }
    if (src.kind == Stmt::Kind::For) {
        auto loopShadow = shadowed;
        if (src.forInit) {
            out->forInit = cloneStmt(*src.forInit, bindings, boundMap, loopShadow);
            if ((src.forInit->kind == Stmt::Kind::VarDecl ||
                 src.forInit->kind == Stmt::Kind::ConstDecl ||
                 src.forInit->kind == Stmt::Kind::ViewDecl) &&
                !src.forInit->name.empty() && src.forInit->name != "<error>") {
                loopShadow.insert(src.forInit->name);
            }
        }
        if (src.expr) out->expr = cloneExpr(*src.expr, bindings, boundMap, &loopShadow);
        if (src.thenBranch)
            out->thenBranch = cloneStmt(*src.thenBranch, bindings, boundMap, loopShadow);
        if (src.elseBranch)
            out->elseBranch = cloneStmt(*src.elseBranch, bindings, boundMap, loopShadow);
        if (src.forStep) out->forStep = cloneStmt(*src.forStep, bindings, boundMap, loopShadow);
        return out;
    }
    if (src.kind == Stmt::Kind::Match) {
        if (src.expr) out->expr = cloneExpr(*src.expr, bindings, boundMap, &shadowed);
        out->arms.reserve(src.arms.size());
        for (const auto& arm : src.arms) {
            MatchArm copy;
            auto armShadow = shadowed;
            for (const auto& pattern : arm.patterns) {
                collectPatternBindingNames(pattern, armShadow);
            }
            for (const auto& pattern : arm.patterns)
                copy.patterns.push_back(std::move(*clonePattern(pattern, bindings, boundMap)));
            if (arm.guard) copy.guard = cloneExpr(*arm.guard, bindings, boundMap, &armShadow);
            if (arm.body) copy.body = cloneStmt(*arm.body, bindings, boundMap, armShadow);
            copy.isElse = arm.isElse;
            copy.loc = arm.loc;
            out->arms.push_back(std::move(copy));
        }
        return out;
    }
    if (src.expr) out->expr = cloneExpr(*src.expr, bindings, boundMap, &shadowed);
    if (src.thenBranch) out->thenBranch = cloneStmt(*src.thenBranch, bindings, boundMap, shadowed);
    if (src.elseBranch) out->elseBranch = cloneStmt(*src.elseBranch, bindings, boundMap, shadowed);
    if (src.forInit) out->forInit = cloneStmt(*src.forInit, bindings, boundMap, shadowed);
    if (src.forStep) out->forStep = cloneStmt(*src.forStep, bindings, boundMap, shadowed);
    if (!src.stmts.empty()) {
        auto scope = shadowed;
        out->stmts.reserve(src.stmts.size());
        for (const auto& stmt : src.stmts) {
            if (!stmt) continue;
            out->stmts.push_back(cloneStmt(*stmt, bindings, boundMap, scope));
            if ((stmt->kind == Stmt::Kind::VarDecl ||
                 stmt->kind == Stmt::Kind::ConstDecl ||
                 stmt->kind == Stmt::Kind::ViewDecl) &&
                !stmt->name.empty() && stmt->name != "<error>") {
                scope.insert(stmt->name);
            }
        }
    }
    return out;
}

std::string encodeAggregateMangle(char prefix, const std::string& ns, const std::string& name,
                                  const std::vector<Type>& args, const Program& program) {
    const std::string qualified = qualifyName(ns, name);
    std::string out;
    out += prefix;
    out += std::to_string(qualified.size());
    out += ':';
    out += qualified;
    out += std::to_string(args.size());
    out += ':';
    for (const auto& arg : args) out += encodeConcreteTypeMangle(arg, program);
    return out;
}

// Delegate instance encodings start with "Gg" (concrete generic) or "Gp" (placeholder)
// so they cannot be confused with legacy "G<id>:" encodings or with each other.
std::string encodeDelegateInstanceMangle(char marker, const std::string& qualified,
                                         const std::vector<Type>& args, const Program& program) {
    std::string out = "G";
    out += marker;
    out += std::to_string(qualified.size());
    out += ':';
    out += qualified;
    out += std::to_string(args.size());
    out += ':';
    for (const auto& arg : args) out += encodeConcreteTypeMangle(arg, program);
    return out;
}

} // namespace

std::string methodTypeArgsMangle(const std::vector<Type>& methodArgs, const Program& program) {
    if (methodArgs.empty()) return {};
    return "$mg" + std::to_string(methodArgs.size()) + "$" +
           encodeTypeArgsMangle(methodArgs, program);
}

bool typeContainsTypeParam(const Type& type) {
    if (type.isTypeParam() || type.isConstParam()) return true;
    if (type.isConstExpr()) return type.constArgHasConstParam;
    if (type.isArray() && type.arrayLengthHasConstParam) return true;
    for (const auto& arg : type.typeArgs) {
        if (typeContainsTypeParam(arg)) return true;
    }
    return false;
}

Type substituteTypeParams(const Type& type, const std::unordered_map<std::string, Type>& bindings) {
    if (type.isTypeParam() || type.isConstParam()) {
        const auto it = bindings.find(type.name);
        if (it != bindings.end()) return it->second;
        return type;
    }
    if (type.isConstExpr()) {
        Type out = type;
        if (out.constArgExpr) {
            out.constArgExpr = std::shared_ptr<Expr>(
                cloneExpr(*out.constArgExpr, bindings, {}).release());
        }
        return out;
    }
    Type out = type;
    if (out.arrayLengthExpr) {
        out.arrayLengthExpr = std::shared_ptr<Expr>(
            cloneExpr(*out.arrayLengthExpr, bindings, {}).release());
    }
    for (auto& arg : out.typeArgs) arg = substituteTypeParams(arg, bindings);
    return out;
}

std::string genericDelegateTemplateName(const Type& type, const Program& program) {
    if (type.kind != Type::Kind::Delegate) return {};
    if (type.delegateId >= 0 &&
        static_cast<std::size_t>(type.delegateId) < program.delegates.size()) {
        const DelegateDef& def =
            *program.delegates[static_cast<std::size_t>(type.delegateId)];
        if (def.templateOrigin >= 0) {
            if (static_cast<std::size_t>(def.templateOrigin) <
                program.delegateTemplates.size()) {
                const DelegateDef& tmpl =
                    *program.delegateTemplates[static_cast<std::size_t>(def.templateOrigin)];
                return qualifyName(tmpl.namespaceName, tmpl.name);
            }
            return qualifyName(def.namespaceName, def.name);
        }
        if (!def.typeParams.empty() || !def.typeArgs.empty() || !type.typeArgs.empty()) {
            return qualifyName(def.namespaceName, def.name);
        }
        return {};
    }
    return type.name;
}

std::string encodeDelegateTypeMangle(const Type& type, const Program& program) {
    if (type.kind != Type::Kind::Delegate) return "?";
    if (type.delegateId >= 0 &&
        static_cast<std::size_t>(type.delegateId) < program.delegates.size()) {
        const DelegateDef& def =
            *program.delegates[static_cast<std::size_t>(type.delegateId)];
        const bool genericInstance = def.templateOrigin >= 0 || !def.typeParams.empty() ||
                                     !def.typeArgs.empty() || !type.typeArgs.empty();
        if (!genericInstance) {
            return "G" + std::to_string(type.delegateId) + ":";
        }
        const std::vector<Type>& args =
            !type.typeArgs.empty() ? type.typeArgs : def.typeArgs;
        return encodeDelegateInstanceMangle('g', genericDelegateTemplateName(type, program),
                                            args, program);
    }
    const std::string identity = genericDelegateTemplateName(type, program);
    return encodeDelegateInstanceMangle('p', identity, type.typeArgs, program);
}

std::string encodeConcreteTypeMangle(const Type& type, const Program& program) {
    switch (type.kind) {
        case Type::Kind::Bool: return "B";
        case Type::Kind::I32: return "I";
        case Type::Kind::U32: return "U";
        case Type::Kind::I64: return "L";
        case Type::Kind::U64: return "Q";
        case Type::Kind::F32: return "F";
        case Type::Kind::F64: return "D";
        case Type::Kind::Str: return "S";
        case Type::Kind::Delegate: return encodeDelegateTypeMangle(type, program);
        case Type::Kind::Array:
            return "A" + std::to_string(type.arrayLength) + ":" + encodeConcreteTypeMangle(type.arrayElement(), program);
        case Type::Kind::ConstInt:
            return "K" + std::to_string(static_cast<std::uint32_t>(
                               static_cast<std::int32_t>(type.constValue))) + ":";
        case Type::Kind::Struct: {
            if (type.structId >= 0 && static_cast<std::size_t>(type.structId) < program.structs.size()) {
                const StructDef& def = *program.structs[static_cast<std::size_t>(type.structId)];
                return encodeAggregateMangle('T', def.namespaceName, def.name, def.typeArgs, program);
            }
            return encodeAggregateMangle('T', {}, type.name, type.typeArgs, program);
        }
        case Type::Kind::Enum:
        case Type::Kind::PayloadEnum: {
            if (type.enumId >= 0 && static_cast<std::size_t>(type.enumId) < program.enums.size()) {
                const EnumDef& def = *program.enums[static_cast<std::size_t>(type.enumId)];
                return encodeAggregateMangle('E', def.namespaceName, def.name, def.typeArgs, program);
            }
            return encodeAggregateMangle('E', {}, type.name, type.typeArgs, program);
        }
        default: return "?";
    }
}

std::string encodeTypeArgsMangle(const std::vector<Type>& args, const Program& program) {
    std::string out;
    for (const auto& arg : args) out += encodeConcreteTypeMangle(arg, program);
    return out;
}

std::string genericArgsKey(const std::vector<Type>& args, const Program& program) {
    return std::to_string(args.size()) + ":" + encodeTypeArgsMangle(args, program);
}

std::string genericMethodArgsKey(const std::vector<Type>& ownerArgs,
                                 const std::vector<Type>& methodArgs, const Program& program) {
    if (methodArgs.empty()) return genericArgsKey(ownerArgs, program);
    return genericArgsKey(ownerArgs, program) + "$m" + genericArgsKey(methodArgs, program);
}

std::string genericFunctionLinkName(const Function& tmpl, const std::vector<Type>& args,
                                    const Program& program) {
    const std::string qualified = qualifyName(tmpl.namespaceName, tmpl.name);
    return qualified + "$g" + std::to_string(args.size()) + "$" +
           encodeTypeArgsMangle(args, program);
}

std::string genericMethodLinkName(const StructDef& ownerTemplate, const std::vector<Type>& args,
                                  const std::string& methodName, const Program& program) {
    return genericMethodLinkName(ownerTemplate, args, methodName, {}, program);
}

std::string genericMethodLinkName(const StructDef& ownerTemplate, const std::vector<Type>& ownerArgs,
                                  const std::string& methodName, const std::vector<Type>& methodArgs,
                                  const Program& program) {
    const std::string owner = qualifyName(ownerTemplate.namespaceName, ownerTemplate.name);
    const bool genericOwner = !ownerArgs.empty() || ownerTemplate.templateOrigin >= 0 ||
                              !ownerTemplate.typeParams.empty() || !ownerTemplate.typeArgs.empty();
    std::string out = owner;
    if (genericOwner) {
        out += "$g" + std::to_string(ownerArgs.size()) + "$" +
               encodeTypeArgsMangle(ownerArgs, program) + "$" + methodName;
    } else {
        out += "$" + methodName;
    }
    out += methodTypeArgsMangle(methodArgs, program);
    return out;
}

std::string genericEnumMethodLinkName(const EnumDef& ownerTemplate, const std::vector<Type>& args,
                                      const std::string& methodName, const Program& program) {
    return genericEnumMethodLinkName(ownerTemplate, args, methodName, {}, program);
}

std::string genericEnumMethodLinkName(const EnumDef& ownerTemplate, const std::vector<Type>& ownerArgs,
                                      const std::string& methodName, const std::vector<Type>& methodArgs,
                                      const Program& program) {
    const std::string owner = qualifyName(ownerTemplate.namespaceName, ownerTemplate.name);
    const bool genericOwner = !ownerArgs.empty() || ownerTemplate.templateOrigin >= 0 ||
                              !ownerTemplate.typeParams.empty() || !ownerTemplate.typeArgs.empty();
    std::string out = owner;
    if (genericOwner) {
        out += "$g" + std::to_string(ownerArgs.size()) + "$" +
               encodeTypeArgsMangle(ownerArgs, program) + "$" + methodName;
    } else {
        out += "$" + methodName;
    }
    out += methodTypeArgsMangle(methodArgs, program);
    return out;
}

std::string interfaceImplLinkName(const Type& self, const std::string& qualifiedInterface,
                                  const std::string& methodName, const Program& program) {
    return encodeConcreteTypeMangle(self, program) + "$tr" +
           std::to_string(qualifiedInterface.size()) + ":" + qualifiedInterface + "$" +
           methodName;
}

std::string interfaceImplLinkName(const Type& self, const std::string& qualifiedInterface,
                                  const std::string& methodName,
                                  const std::vector<Type>& methodArgs, const Program& program) {
    return interfaceImplLinkName(self, qualifiedInterface, methodName, program) +
           methodTypeArgsMangle(methodArgs, program);
}

std::string genericTemplateDisplayName(const std::string& name,
                                       const std::vector<TypeParam>& params) {
    std::string out = name + "<";
    for (std::size_t i = 0; i < params.size(); ++i) {
        if (i != 0) out += ", ";
        if (params[i].isConst) {
            out += "const " + params[i].name + ": i32";
        } else {
            out += params[i].name;
        }
    }
    out += ">";
    return out;
}

std::string genericInstanceDisplayName(const std::string& name, const std::vector<Type>& args) {
    if (args.empty()) return name;
    std::string out = name + "<";
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (i != 0) out += ", ";
        out += typeName(args[i]);
    }
    out += ">";
    return out;
}

std::string genericMethodDisplayName(const std::string& ownerName,
                                     const std::vector<Type>& ownerArgs,
                                     const std::string& methodName,
                                     const std::vector<Type>& methodArgs) {
    return genericInstanceDisplayName(ownerName, ownerArgs) + "." +
           genericInstanceDisplayName(methodName, methodArgs);
}

std::unordered_map<std::string, Type> combineMethodTypeBindings(
    const std::vector<TypeParam>& ownerTypeParams, const std::vector<Type>& ownerArgs,
    const std::vector<TypeParam>& methodTypeParams, const std::vector<Type>& methodArgs) {
    std::unordered_map<std::string, Type> out;
    for (std::size_t i = 0; i < ownerTypeParams.size() && i < ownerArgs.size(); ++i) {
        bool shadowedByMethod = false;
        for (const auto& param : methodTypeParams) {
            if (param.name == ownerTypeParams[i].name) {
                shadowedByMethod = true;
                break;
            }
        }
        if (!shadowedByMethod) out[ownerTypeParams[i].name] = ownerArgs[i];
    }
    for (std::size_t i = 0; i < methodTypeParams.size() && i < methodArgs.size(); ++i) {
        out[methodTypeParams[i].name] = methodArgs[i];
    }
    return out;
}

std::unique_ptr<StructDef> cloneStructTemplateForInstance(
    const StructDef& tmpl, const std::unordered_map<std::string, Type>& bindings,
    int templateOrigin, const std::vector<Type>& concreteArgs) {
    auto out = std::make_unique<StructDef>();
    out->name = tmpl.name;
    out->namespaceName = tmpl.namespaceName;
    out->usings = tmpl.usings;
    out->isPublic = tmpl.isPublic;
    out->loc = tmpl.loc;
    const ProvenanceContext boundMap = collectBoundContext(tmpl.typeParams);
    out->fields.reserve(tmpl.fields.size());
    for (const auto& field : tmpl.fields) {
        StructField copy;
        copy.type = substituteTypeParams(field.type, bindings);
        copy.name = field.name;
        copy.isPublic = field.isPublic;
        copy.loc = field.loc;
        copy.offset = 0;
        copy.provenance = provenanceForTemplateType(field.type, boundMap);
        mergeProvenance(copy.provenance, field.provenance);
        out->fields.push_back(std::move(copy));
    }
    out->size = 0;
    out->align = 1;
    out->id = -1;
    out->typeParams.clear();
    out->methods.clear();
    out->templateOrigin = templateOrigin;
    out->typeArgs = concreteArgs;
    return out;
}

std::unique_ptr<EnumDef> cloneEnumTemplateForInstance(
    const EnumDef& tmpl, const std::unordered_map<std::string, Type>& bindings,
    int templateOrigin, const std::vector<Type>& concreteArgs) {
    auto out = std::make_unique<EnumDef>();
    out->name = tmpl.name;
    out->namespaceName = tmpl.namespaceName;
    out->usings = tmpl.usings;
    out->isPublic = tmpl.isPublic;
    out->loc = tmpl.loc;
    const ProvenanceContext boundMap = collectBoundContext(tmpl.typeParams);
    out->variants.reserve(tmpl.variants.size());
    for (const auto& variant : tmpl.variants) {
        EnumVariant copy;
        copy.name = variant.name;
        copy.value = variant.value;
        copy.hasExplicitValue = variant.hasExplicitValue;
        copy.loc = variant.loc;
        copy.payloadTypes.reserve(variant.payloadTypes.size());
        copy.payloadProvenance.reserve(variant.payloadTypes.size());
        for (std::size_t pi = 0; pi < variant.payloadTypes.size(); ++pi) {
            const Type& payloadType = variant.payloadTypes[pi];
            copy.payloadTypes.push_back(substituteTypeParams(payloadType, bindings));
            BoundProvenance provenance = provenanceForTemplateType(payloadType, boundMap);
            if (pi < variant.payloadProvenance.size()) {
                mergeProvenance(provenance, variant.payloadProvenance[pi]);
            }
            copy.payloadProvenance.push_back(std::move(provenance));
        }
        copy.payloadOffsets.clear();
        copy.hasPayloadList = variant.hasPayloadList;
        out->variants.push_back(std::move(copy));
    }
    out->id = -1;
    out->hasPayload = false;
    out->size = 0;
    out->align = 1;
    out->payloadOffset = 0;
    out->payloadAlign = 1;
    out->payloadSize = 0;
    out->typeParams.clear();
    out->methods.clear();
    out->templateOrigin = templateOrigin;
    out->typeArgs = concreteArgs;
    return out;
}

std::unique_ptr<DelegateDef> cloneDelegateTemplateForInstance(
    const DelegateDef& tmpl, const std::unordered_map<std::string, Type>& bindings,
    int templateOrigin, const std::vector<Type>& concreteArgs) {
    auto out = std::make_unique<DelegateDef>();
    out->name = tmpl.name;
    out->namespaceName = tmpl.namespaceName;
    out->usings = tmpl.usings;
    out->isPublic = tmpl.isPublic;
    out->loc = tmpl.loc;
    const ProvenanceContext boundMap = collectBoundContext(tmpl.typeParams);
    out->returnType = substituteTypeParams(tmpl.returnType, bindings);
    out->params.reserve(tmpl.params.size());
    for (const auto& param : tmpl.params) {
        Param copy;
        copy.type = substituteTypeParams(param.type, bindings);
        copy.mode = param.mode;
        copy.name = param.name;
        copy.loc = param.loc;
        copy.slot = -1;
        copy.isMut = param.isMut;
        copy.provenance = provenanceForTemplateType(param.type, boundMap);
        mergeProvenance(copy.provenance, param.provenance);
        out->params.push_back(std::move(copy));
    }
    out->id = -1;
    out->typeParams.clear();
    out->templateOrigin = templateOrigin;
    out->typeArgs = concreteArgs;
    return out;
}

std::unique_ptr<Function> cloneFunctionTemplateForInstance(
    const Function& tmpl, const std::unordered_map<std::string, Type>& bindings,
    int templateOrigin, const std::vector<Type>& concreteArgs, const std::string& linkName,
    int ownerId, const std::vector<TypeParam>* ownerTypeParams) {
    auto out = std::make_unique<Function>();
    const ProvenanceContext boundMap = collectCombinedBoundContext(ownerTypeParams, tmpl.typeParams);
    out->name = tmpl.name;
    out->namespaceName = tmpl.namespaceName;
    out->usings = tmpl.usings;
    out->linuxLibrary.clear();
    out->windowsLibrary.clear();
    out->isPublic = tmpl.isPublic;
    out->isUnsafe = tmpl.isUnsafe;
    out->isExport = false;
    out->isMethod = tmpl.isMethod;
    out->ownerIsEnum = tmpl.ownerIsEnum;
    out->mutatesReceiver = tmpl.mutatesReceiver;
    out->methodKind = tmpl.methodKind;
    out->interfaceName = tmpl.interfaceName;
    out->resolvedInterfaceName = tmpl.resolvedInterfaceName;
    out->implKey = tmpl.implKey;
    out->interfaceId = tmpl.interfaceId;
    out->implId = tmpl.implId;
    out->ownerName = tmpl.ownerName;
    out->ownerId = ownerId;
    out->ownerTemplateIndex = tmpl.ownerTemplateIndex;
    out->returnType = substituteTypeParams(tmpl.returnType, bindings);
    out->params.reserve(tmpl.params.size());
    for (const auto& param : tmpl.params) {
        Param copy;
        copy.type = substituteTypeParams(param.type, bindings);
        copy.mode = param.mode;
        copy.name = param.name;
        copy.loc = param.loc;
        copy.slot = -1;
        copy.isMut = param.isMut;
        copy.provenance = provenanceForTemplateType(param.type, boundMap);
        mergeProvenance(copy.provenance, param.provenance);
        out->params.push_back(std::move(copy));
    }
    if (tmpl.body) {
        std::unordered_set<std::string> shadowed;
        for (const auto& param : tmpl.params) {
            if (!param.name.empty() && param.name != "<error>") shadowed.insert(param.name);
        }
        out->body = cloneStmt(*tmpl.body, bindings, boundMap, shadowed);
    }
    out->loc = tmpl.loc;
    out->localCount = 0;
    out->typeParams.clear();
    out->templateOrigin = templateOrigin;
    out->typeArgs = concreteArgs;
    out->setLinkName(linkName);
    return out;
}

std::unique_ptr<Function> cloneMethodTemplateForInstance(
    const Function& tmpl, const std::vector<TypeParam>& ownerTypeParams,
    const std::vector<Type>& ownerArgs, const std::vector<Type>& methodArgs,
    int ownerTemplateOrigin, const std::string& linkName, int ownerId) {
    const auto bindings =
        combineMethodTypeBindings(ownerTypeParams, ownerArgs, tmpl.typeParams, methodArgs);
    auto out = cloneFunctionTemplateForInstance(tmpl, bindings, ownerTemplateOrigin, ownerArgs,
                                                linkName, ownerId, &ownerTypeParams);
    out->methodTypeArgs = methodArgs;
    if (ownerTemplateOrigin >= 0) out->ownerTemplateIndex = ownerTemplateOrigin;
    return out;
}

} // namespace nife
