#pragma once

#include "frontend/token.h"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace nife {

struct Expr;

struct Type {
    enum class Kind { Error, Void, Bool, I32, I64, U32, U64, F32, F64, Str, Buffer, TypeParam, Struct, Enum, PayloadEnum, Array, Delegate, ConstInt, ConstParam, ConstExpr };

    Kind kind = Kind::Error;
    int structId = -1;
    std::string name;
    int enumId = -1;
    std::vector<Type> typeArgs;
    bool hasExplicitTypeArgs = false;
    std::uint32_t arrayLength = 0;
    int delegateId = -1;
    std::shared_ptr<Expr> arrayLengthExpr;  // Unresolved length expression; may persist through symbolic interface/impl signature resolution.
    std::int64_t constValue = 0;            // ConstInt concrete value (i32 range).
    bool arrayLengthHasConstParam = false;  // Length expression references a const parameter; may persist through symbolic interface/impl signature resolution.
    std::shared_ptr<Expr> constArgExpr;       // ConstExpr: deferred inline const generic argument expression; may persist through symbolic interface/impl signature resolution.
    bool constArgHasConstParam = false;       // constArgExpr references a const parameter; may persist through symbolic interface/impl signature resolution.

    static const Type Error;
    static const Type Void;
    static const Type Bool;
    static const Type I32;
    static const Type I64;
    static const Type U32;
    static const Type U64;
    static const Type F32;
    static const Type F64;
    static const Type Str;
    static const Type Buffer;

    static Type structType(int id, std::string name = {}) {
        Type t;
        t.kind = Kind::Struct;
        t.structId = id;
        t.name = std::move(name);
        return t;
    }

    static Type enumType(int id, std::string name = {}) {
        Type t;
        t.kind = Kind::Enum;
        t.enumId = id;
        t.name = std::move(name);
        return t;
    }

    static Type payloadEnumType(int id, std::string name = {}) {
        Type t;
        t.kind = Kind::PayloadEnum;
        t.enumId = id;
        t.name = std::move(name);
        return t;
    }

    static Type typeParam(std::string name) {
        Type t;
        t.kind = Kind::TypeParam;
        t.name = std::move(name);
        return t;
    }

    static Type constInt(std::int64_t value) {
        Type t;
        t.kind = Kind::ConstInt;
        t.constValue = value;
        return t;
    }

    static Type constParam(std::string name) {
        Type t;
        t.kind = Kind::ConstParam;
        t.name = std::move(name);
        return t;
    }

    static Type constExpr(std::shared_ptr<Expr> expr, bool hasConstParam) {
        Type t;
        t.kind = Kind::ConstExpr;
        t.constArgExpr = std::move(expr);
        t.constArgHasConstParam = hasConstParam;
        return t;
    }

    static Type arrayType(Type element, std::uint32_t length) {
        Type t;
        t.kind = Kind::Array;
        t.typeArgs.push_back(std::move(element));
        t.arrayLength = length;
        return t;
    }

    static Type delegateType(int id, std::string name = {}) {
        Type t;
        t.kind = Kind::Delegate;
        t.delegateId = id;
        t.name = std::move(name);
        return t;
    }

    bool isArray() const { return kind == Kind::Array; }
    Type& arrayElement() { return typeArgs.front(); }
    const Type& arrayElement() const { return typeArgs.front(); }
    bool isAggregate() const { return kind == Kind::Struct || kind == Kind::PayloadEnum || kind == Kind::Delegate || isArray(); }
    bool isEnum() const { return kind == Kind::Enum || kind == Kind::PayloadEnum; }
    bool isPayloadEnum() const { return kind == Kind::PayloadEnum; }
    bool isTypeParam() const { return kind == Kind::TypeParam; }
    bool isConstParam() const { return kind == Kind::ConstParam; }
    bool isConstInt() const { return kind == Kind::ConstInt; }
    bool isConstExpr() const { return kind == Kind::ConstExpr; }
    bool hasTypeArgs() const { return !isArray() && (!typeArgs.empty() || hasExplicitTypeArgs); }

    bool operator==(const Type& other) const {
        return kind == other.kind && structId == other.structId && enumId == other.enumId &&
               delegateId == other.delegateId && name == other.name &&
               arrayLengthExpr == other.arrayLengthExpr &&
               arrayLength == other.arrayLength && typeArgs == other.typeArgs &&
               constValue == other.constValue &&
               arrayLengthHasConstParam == other.arrayLengthHasConstParam &&
               constArgExpr == other.constArgExpr &&
               constArgHasConstParam == other.constArgHasConstParam;
    }
    bool operator!=(const Type& other) const { return !(*this == other); }
};

inline const Type Type::Error{Type::Kind::Error, -1, {}, -1, {}, false, 0, -1, {}, 0, false, {}, false};
inline const Type Type::Void{Type::Kind::Void, -1, {}, -1, {}, false, 0, -1, {}, 0, false, {}, false};
inline const Type Type::Bool{Type::Kind::Bool, -1, {}, -1, {}, false, 0, -1, {}, 0, false, {}, false};
inline const Type Type::I32{Type::Kind::I32, -1, {}, -1, {}, false, 0, -1, {}, 0, false, {}, false};
inline const Type Type::I64{Type::Kind::I64, -1, {}, -1, {}, false, 0, -1, {}, 0, false, {}, false};
inline const Type Type::U32{Type::Kind::U32, -1, {}, -1, {}, false, 0, -1, {}, 0, false, {}, false};
inline const Type Type::U64{Type::Kind::U64, -1, {}, -1, {}, false, 0, -1, {}, 0, false, {}, false};
inline const Type Type::F32{Type::Kind::F32, -1, {}, -1, {}, false, 0, -1, {}, 0, false, {}, false};
inline const Type Type::F64{Type::Kind::F64, -1, {}, -1, {}, false, 0, -1, {}, 0, false, {}, false};
inline const Type Type::Str{Type::Kind::Str, -1, {}, -1, {}, false, 0, -1, {}, 0, false, {}, false};
inline const Type Type::Buffer{Type::Kind::Buffer, -1, {}, -1, {}, false, 0, -1, {}, 0, false, {}, false};

enum class Mode { Value, In, Ref };

inline bool isInteger(const Type& t) {
    return t == Type::I32 || t == Type::I64 || t == Type::U32 || t == Type::U64;
}
inline bool isFloat(const Type& t) { return t == Type::F32 || t == Type::F64; }
inline bool isNumeric(const Type& t) { return isInteger(t) || isFloat(t); }
inline bool isSigned(const Type& t) { return t == Type::I32 || t == Type::I64; }
inline bool is64Bit(const Type& t) {
    return t == Type::I64 || t == Type::U64 || t == Type::F64 || t == Type::Str || t == Type::Buffer;
}
inline bool isAggregate(const Type& t) { return t.isAggregate(); }
inline int bitWidth(const Type& t) { return is64Bit(t) ? 64 : 32; }

inline std::string typeName(const Type& t) {
    switch (t.kind) {
        case Type::Kind::Void: return "void";
        case Type::Kind::Bool: return "bool";
        case Type::Kind::I32: return "i32";
        case Type::Kind::I64: return "i64";
        case Type::Kind::U32: return "u32";
        case Type::Kind::U64: return "u64";
        case Type::Kind::F32: return "f32";
        case Type::Kind::F64: return "f64";
        case Type::Kind::Str: return "str";
        case Type::Kind::Buffer: return "buffer";
        case Type::Kind::Array: return "[" + typeName(t.arrayElement()) + "; " +
                                       (t.arrayLengthExpr && t.arrayLength == 0 ? std::string("...")
                                                                                 : std::to_string(t.arrayLength)) + "]";
        case Type::Kind::Delegate: {
            if (t.name.empty()) return "<delegate>";
            if (!t.hasTypeArgs()) return t.name;
            std::string out = t.name + "<";
            for (std::size_t i = 0; i < t.typeArgs.size(); ++i) {
                if (i != 0) out += ", ";
                out += typeName(t.typeArgs[i]);
            }
            out += ">";
            return out;
        }
        case Type::Kind::TypeParam: return t.name.empty() ? "<type>" : t.name;
        case Type::Kind::ConstInt: return std::to_string(t.constValue);
        case Type::Kind::ConstParam: return t.name.empty() ? "<const>" : t.name;
        case Type::Kind::ConstExpr: return "<const expr>";
        case Type::Kind::Struct:
        case Type::Kind::Enum:
        case Type::Kind::PayloadEnum: {
            if (t.name.empty()) return t.kind == Type::Kind::Struct ? "<struct>" : "<enum>";
            if (!t.hasTypeArgs()) return t.name;
            std::string out = t.name + "<";
            for (std::size_t i = 0; i < t.typeArgs.size(); ++i) {
                if (i != 0) out += ", ";
                out += typeName(t.typeArgs[i]);
            }
            out += ">";
            return out;
        }
        default: return "<error>";
    }
}

enum class UsingKind { Unresolved, Namespace, Selective, Alias, Invalid };

struct UsingDecl {
    std::string path;
    std::string alias;
    SourceLoc loc;
    UsingKind kind = UsingKind::Unresolved;
    std::string target;
};

struct Expr;
struct Stmt;
struct MatchExprArm;

// Sema-only provenance for values whose static type originated from a bounded
// generic type parameter (including the synthetic Self bound). This is carried
// through template cloning and never affects layout, codegen, or type equality.
struct BoundProvenance {
    bool hasOrigin = false;
    std::vector<int> interfaces;
    // Origins of nested generic type arguments, aligned with the value's static
    // type arguments so unbounded wrappers can forward outer bound origins.
    std::vector<BoundProvenance> typeArgs;
};

struct Param {
    Type type = Type::Error;
    Mode mode = Mode::Value;
    std::string name;
    SourceLoc loc;
    int slot = -1;
    bool isMut = false;
    BoundProvenance provenance;
};

struct PatternBinding {
    std::string name;
    SourceLoc loc;
    Type type = Type::Error;
    int slot = -1;
    bool isMutable = false;
    BoundProvenance provenance;
    // Typed pattern ascription carried on legacy flat bindings too.
    bool hasTypeAscription = false;
    Type ascriptionType = Type::Error;
    SourceLoc ascriptionLoc;
};

struct Pattern;
struct PatternField {
    std::string name;
    SourceLoc loc;
    bool shorthand = false;
    int fieldIndex = -1;
    std::unique_ptr<Pattern> pattern;
};

struct Pattern {
    enum class Kind { Path, Wildcard, Binding, Struct, Or, Literal };

    Kind kind = Kind::Path;
    SourceLoc loc;

    // Legacy / resolved path fields kept compatible with current sema and codegen.
    std::string path;
    int enumId = -1;
    int variant = -1;
    std::int32_t discriminant = 0;
    bool hasBindingList = false;
    bool malformed = false;
    std::vector<PatternBinding> bindings;

    // M2 recursive pattern representation.
    std::string name;  // Binding name; "_" for wildcard.
    bool isMutable = false;
    bool hasTypeAscription = false;
    Type ascriptionType = Type::Error;
    SourceLoc ascriptionLoc;
    Type resolvedType = Type::Error;  // sema-only expected/resolved type.
    int bindingSlot = -1;             // sema-only slot for Binding/Wildcard.
    BoundProvenance provenance;
    std::vector<Type> typeArgs;  // explicit generic args on Path/Struct pattern paths.
    bool hasExplicitTypeArgs = false;
    int structId = -1;  // sema-only resolved struct target.
    std::vector<std::unique_ptr<Pattern>> subpatterns;  // Path payload positional patterns.
    std::vector<PatternField> fields;                   // Struct pattern fields.
    std::vector<std::unique_ptr<Pattern>> alternatives; // Or-pattern alternatives.
    // Literal scalar patterns: integer (possibly negated) or bool.
    bool literalIsBool = false;
    bool literalIsString = false;
    bool literalNegated = false;
    bool literalOverflow = false;
    std::uint64_t literalValue = 0;  // Parsed token value (bool: 0/1).
    std::uint64_t literalBits = 0;   // Sema-resolved two's-complement bits at the scrutinee width.
    std::string literalText;         // String literal/constant bytes.
    // Integer range patterns: literalValue/literalBits hold the low bound.
    bool literalIsRange = false;
    bool rangeOpenStart = false;
    bool rangeOpenEnd = false;
    bool rangeInclusive = false;
    bool rangeEndNegated = false;
    bool rangeEndOverflow = false;
    std::uint64_t rangeEndValue = 0;  // Parsed end token magnitude.
    std::uint64_t rangeEndBits = 0;   // Sema-resolved end bits at scrutinee width.
    std::string rangeStartPath;       // Named constant low endpoint (when non-empty).
    std::string rangeEndPath;         // Named constant high endpoint (when non-empty).
};

struct ClosureCapture {
    std::string name;
    Type type = Type::Error;
    int sourceSlot = -1;
    std::uint32_t envOffset = 0;
    bool indirect = false;
};

struct EqualityOpBinding {
    Type type = Type::Error;
    int functionIndex = -1;
    bool negated = false;
};

struct Expr {
    enum class Kind { IntLit, BoolLit, FloatLit, StringLit, Var, Unary, Binary, Assign, Call, MethodCall, DelegateCall, FunctionLit, DelegateValue, EnvLoad, Ternary, Try, Cast, Index, Member, Construct, EnumValue, EnumConstruct, Match, ArrayLit, ArrayRepeat };
    Kind kind = Kind::IntLit;
    SourceLoc loc;
    Type type = Type::Error;
    Type castType = Type::Error;
    Mode mode = Mode::Value;
    bool indirect = false;
    bool take = false;
    bool constant = false;
    bool rvalueReceiver = false;  // Method receiver argument staged from a Copy rvalue temporary.
    std::string builtin;
    std::uint64_t intValue = 0;
    bool intOverflow = false;
    bool boolValue = false;
    TokenKind op = TokenKind::End;
    std::string name;
    std::unique_ptr<Expr> a;
    std::unique_ptr<Expr> b;
    std::unique_ptr<Expr> c;
    std::shared_ptr<Expr> arrayCountExpr;  // Parser-only repeat count expression; read by sema.
    std::vector<std::unique_ptr<Expr>> args;
    std::vector<Type> typeArgs;
    bool hasExplicitTypeArgs = false;
    int symbol = -1;
    std::vector<EqualityOpBinding> equalityBindings;  // Resolved per-type equality operators.
    int field = -1;
    int enumId = -1;
    int variant = -1;
    std::int32_t discriminant = 0;
    bool tryIsResult = false;
    int interfaceId = -1;
    BoundProvenance provenance;
    std::vector<MatchExprArm> matchArms;
    std::vector<Param> params;
    std::unique_ptr<Stmt> fnBody;
    bool exhaustive = false;
    std::uint32_t envOffset = 0;
    std::vector<ClosureCapture> captures;
    int envSlot = -1;
    std::uint32_t envSize = 0;
    bool delegateFrameEnv = false;
    bool delegateInParam = false;
    bool envIndirect = false;
};

struct MatchExprArm {
    std::vector<Pattern> patterns;
    std::unique_ptr<Expr> guard;
    std::unique_ptr<Expr> body;
    bool isElse = false;
    SourceLoc loc;
};

struct Stmt;
struct MatchArm {
    std::vector<Pattern> patterns;
    std::unique_ptr<Expr> guard;
    std::unique_ptr<Stmt> body;
    bool isElse = false;
    SourceLoc loc;
};

struct Stmt {
    enum class Kind { VarDecl, ConstDecl, ExprStmt, Drop, Return, If, While, For, DoWhile, Break, Continue, Block, Match, ViewDecl };
    Kind kind = Kind::Block;
    SourceLoc loc;
    Mode mode = Mode::Value;
    bool isMut = false;
    bool unsafeBlock = false;
    bool exhaustive = false;
    Type declaredType = Type::Error;
    BoundProvenance provenance;
    std::string name;
    int localSlot = -1;
    std::unique_ptr<Expr> expr;
    std::unique_ptr<Stmt> thenBranch;
    std::unique_ptr<Stmt> elseBranch;
    std::unique_ptr<Stmt> forInit;   // For: optional initializer (VarDecl or ExprStmt)
    std::unique_ptr<Stmt> forStep;   // For: optional step (ExprStmt)
    std::vector<std::unique_ptr<Stmt>> stmts;
    std::vector<MatchArm> arms;
};

struct StructField {
    Type type = Type::Error;
    std::string name;
    bool isPublic = false;
    SourceLoc loc;
    std::uint32_t offset = 0;
    BoundProvenance provenance;
};

struct TypeBound {
    Type type = Type::Error;
    SourceLoc loc;
    std::string rawName;
    std::string resolvedName;
    int interfaceId = -1;
};

struct TypeParam {
    std::string name;
    SourceLoc loc;
    std::vector<TypeBound> bounds;
    bool isConst = false;
    Type constType = Type::Error;
};

struct Function;

struct StructDef {
    std::string name;
    std::string namespaceName;
    std::vector<UsingDecl> usings;
    bool isPublic = false;
    SourceLoc loc;
    std::vector<StructField> fields;
    std::vector<std::size_t> ownedFields;
    std::uint32_t size = 0;
    std::uint32_t align = 1;
    int id = -1;
    std::vector<TypeParam> typeParams;
    std::vector<std::unique_ptr<Function>> methods;
    int templateOrigin = -1;
    std::vector<Type> typeArgs;
    bool isGeneric() const { return !typeParams.empty(); }
};

struct EnumVariant {
    std::string name;
    std::int32_t value = 0;
    bool hasExplicitValue = false;
    std::unique_ptr<Expr> explicitValueExpr;
    SourceLoc loc;
    std::vector<Type> payloadTypes;
    std::vector<std::uint32_t> payloadOffsets;
    std::vector<BoundProvenance> payloadProvenance;
    bool hasPayloadList = false;
};

struct EnumDef {
    std::string name;
    std::string namespaceName;
    std::vector<UsingDecl> usings;
    bool isPublic = false;
    SourceLoc loc;
    std::vector<EnumVariant> variants;
    int id = -1;
    bool hasPayload = false;
    std::uint32_t size = 0;
    std::uint32_t align = 1;
    std::uint32_t payloadOffset = 0;
    std::uint32_t payloadAlign = 1;
    std::uint32_t payloadSize = 0;
    std::vector<TypeParam> typeParams;
    std::vector<std::unique_ptr<Function>> methods;
    int templateOrigin = -1;
    std::vector<Type> typeArgs;
    bool isGeneric() const { return !typeParams.empty(); }
};

enum class MethodKind {
    Inherent,
    InterfaceRequired,
    InterfaceDefault,
    InterfaceImpl,
    SynthesizedDefault
};

struct Function {
    std::string name;
    std::string namespaceName;
    std::vector<UsingDecl> usings;
    std::string linuxLibrary;
    std::string windowsLibrary;
    bool isPublic = false;
    bool isUnsafe = false;
    bool isExport = false;
    bool isMethod = false;
    bool isClosure = false;
    bool ownerIsEnum = false;
    bool mutatesReceiver = false;
    MethodKind methodKind = MethodKind::Inherent;
    std::string interfaceName;
    std::string resolvedInterfaceName;
    std::string implKey;
    int interfaceId = -1;
    int implId = -1;
    std::string ownerName;
    int ownerId = -1;
    int ownerTemplateIndex = -1;
    Type returnType = Type::Error;
    std::vector<Param> params;
    std::unique_ptr<Stmt> body;
    SourceLoc loc;
    int localCount = 0;
    std::vector<TypeParam> typeParams;
    int templateOrigin = -1;
    std::vector<Type> typeArgs;
    std::vector<Type> methodTypeArgs;
    std::vector<int> pinnedSlots;
    std::string explicitLinkName;

    bool isExternal() const { return !linuxLibrary.empty(); }
    bool isGeneric() const { return !typeParams.empty(); }
    bool isInterfaceMethod() const {
        return methodKind == MethodKind::InterfaceRequired ||
               methodKind == MethodKind::InterfaceDefault ||
               methodKind == MethodKind::InterfaceImpl ||
               methodKind == MethodKind::SynthesizedDefault;
    }
    bool isDefaultMethod() const {
        return methodKind == MethodKind::InterfaceDefault ||
               methodKind == MethodKind::SynthesizedDefault;
    }
    bool hasExplicitLinkName() const { return !explicitLinkName.empty(); }
    void setLinkName(std::string linkName) {
        explicitLinkName = std::move(linkName);
        linkedName_.clear();
    }
    const std::string& linkName() const {
        if (!explicitLinkName.empty()) return explicitLinkName;
        if (linkedName_.empty()) {
            if (isMethod) {
                if (isInterfaceMethod()) {
                    const std::string iface =
                        resolvedInterfaceName.empty() ? interfaceName : resolvedInterfaceName;
                    linkedName_ = "$tr$" + iface + "$" + name;
                } else {
                    const std::string owner = namespaceName.empty() ? ownerName : namespaceName + "." + ownerName;
                    linkedName_ = owner + "$" + name;
                }
            } else {
                linkedName_ = namespaceName.empty() ? name : namespaceName + "." + name;
            }
        }
        return linkedName_;
    }

private:
    mutable std::string linkedName_;
public:
};

struct InterfaceDef {
    std::string name;
    std::string resolvedName;
    std::string namespaceName;
    std::vector<UsingDecl> usings;
    bool isPublic = false;
    SourceLoc loc;
    std::vector<TypeParam> typeParams;
    std::vector<TypeBound> supertraits;
    std::vector<std::unique_ptr<Function>> methods;
    int id = -1;
    bool isGeneric() const { return !typeParams.empty(); }
};

struct ImplDef {
    std::string interfaceName;
    std::string resolvedInterfaceName;
    Type interfaceType = Type::Error;
    SourceLoc interfaceLoc;
    std::string targetName;
    std::string resolvedTargetName;
    Type targetType = Type::Error;
    Type resolvedTargetType = Type::Error;
    SourceLoc targetLoc;
    std::string namespaceName;
    std::vector<UsingDecl> usings;
    SourceLoc loc;
    std::vector<TypeParam> typeParams;
    std::vector<std::unique_ptr<Function>> methods;
    int interfaceId = -1;
    int id = -1;
    bool isGeneric() const { return !typeParams.empty(); }
};

struct DelegateDef {
    std::string name;
    std::string namespaceName;
    std::vector<UsingDecl> usings;
    bool isPublic = false;
    Type returnType = Type::Error;
    std::vector<Param> params;
    SourceLoc loc;
    int id = -1;
    std::vector<TypeParam> typeParams;
    int templateOrigin = -1;
    std::vector<Type> typeArgs;
    bool isGeneric() const { return !typeParams.empty(); }
};

struct OperatorDef {
    std::string namespaceName;
    std::vector<UsingDecl> usings;
    bool isPublic = false;
    TokenKind op = TokenKind::End;
    Type returnType = Type::Error;
    std::vector<Param> params;
    std::vector<TypeParam> typeParams;
    std::unique_ptr<Stmt> body;
    SourceLoc loc;
};

struct ConstDecl {
    std::string name;
    std::string namespaceName;
    std::vector<UsingDecl> usings;
    bool isPublic = false;
    Type declaredType = Type::Error;
    std::unique_ptr<Expr> value;
    SourceLoc loc;
    int id = -1;
};

struct Program {
    std::string namespaceName;
    std::vector<UsingDecl> usings;
    std::vector<std::unique_ptr<StructDef>> structs;
    std::vector<std::unique_ptr<EnumDef>> enums;
    std::vector<std::unique_ptr<Function>> functions;
    std::vector<std::unique_ptr<ConstDecl>> constants;
    std::vector<std::unique_ptr<DelegateDef>> delegates;
    std::vector<std::unique_ptr<OperatorDef>> operators;
    std::vector<std::unique_ptr<InterfaceDef>> interfaces;
    std::vector<std::unique_ptr<ImplDef>> impls;
    std::vector<std::unique_ptr<StructDef>> structTemplates;
    std::vector<std::unique_ptr<EnumDef>> enumTemplates;
    std::vector<std::unique_ptr<Function>> functionTemplates;
    std::vector<std::unique_ptr<DelegateDef>> delegateTemplates;

    bool isMove(const Type& type) const {
        if (type.isArray()) return isMove(type.arrayElement());
        if (type == Type::Buffer) return true;
        return type.kind == Type::Kind::Struct && type.structId >= 0 &&
               static_cast<std::size_t>(type.structId) < structs.size() &&
               !structs[static_cast<std::size_t>(type.structId)]->ownedFields.empty();
    }
};

}
