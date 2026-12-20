#pragma once

#include "frontend/token.h"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace nife {

struct Type {
    enum class Kind { Error, Void, Bool, I32, I64, U32, U64, F32, F64, Str, Buffer, Struct, Enum, PayloadEnum };

    Kind kind = Kind::Error;
    int structId = -1;
    std::string name;
    int enumId = -1;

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

    bool isAggregate() const { return kind == Kind::Struct || kind == Kind::PayloadEnum; }
    bool isEnum() const { return kind == Kind::Enum || kind == Kind::PayloadEnum; }
    bool isPayloadEnum() const { return kind == Kind::PayloadEnum; }

    bool operator==(const Type& other) const {
        return kind == other.kind && structId == other.structId && enumId == other.enumId && name == other.name;
    }
    bool operator!=(const Type& other) const { return !(*this == other); }
};

inline const Type Type::Error{Type::Kind::Error, -1, {}};
inline const Type Type::Void{Type::Kind::Void, -1, {}};
inline const Type Type::Bool{Type::Kind::Bool, -1, {}};
inline const Type Type::I32{Type::Kind::I32, -1, {}};
inline const Type Type::I64{Type::Kind::I64, -1, {}};
inline const Type Type::U32{Type::Kind::U32, -1, {}};
inline const Type Type::U64{Type::Kind::U64, -1, {}};
inline const Type Type::F32{Type::Kind::F32, -1, {}};
inline const Type Type::F64{Type::Kind::F64, -1, {}};
inline const Type Type::Str{Type::Kind::Str, -1, {}};
inline const Type Type::Buffer{Type::Kind::Buffer, -1, {}};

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
        case Type::Kind::Struct: return t.name.empty() ? "<struct>" : t.name;
        case Type::Kind::Enum:
        case Type::Kind::PayloadEnum: return t.name.empty() ? "<enum>" : t.name;
        default: return "<error>";
    }
}

struct Expr;
struct MatchExprArm;

struct PatternBinding {
    std::string name;
    SourceLoc loc;
    Type type = Type::Error;
    int slot = -1;
};

struct Pattern {
    SourceLoc loc;
    std::string path;
    int enumId = -1;
    int variant = -1;
    std::int32_t discriminant = 0;
    bool hasBindingList = false;
    bool malformed = false;
    std::vector<PatternBinding> bindings;

    // Transitional adapter for codegen paths that still treat patterns as
    // expression nodes; codegen consumes the fields above once updated.
    const Expr* get() const { return compatExpr(); }
    const Expr* operator->() const { return compatExpr(); }
    const Expr& operator*() const { return *compatExpr(); }
    explicit operator bool() const { return !malformed; }

private:
    const Expr* compatExpr() const;
};

struct Expr {
    enum class Kind { IntLit, BoolLit, FloatLit, StringLit, Var, Unary, Binary, Assign, Call, MethodCall, Ternary, Cast, Index, Member, Construct, EnumValue, EnumConstruct, Match };
    Kind kind = Kind::IntLit;
    SourceLoc loc;
    Type type = Type::Error;
    Type castType = Type::Error;
    Mode mode = Mode::Value;
    bool indirect = false;
    bool take = false;
    std::string builtin;
    std::uint64_t intValue = 0;
    bool intOverflow = false;
    bool boolValue = false;
    TokenKind op = TokenKind::End;
    std::string name;
    std::unique_ptr<Expr> a;
    std::unique_ptr<Expr> b;
    std::unique_ptr<Expr> c;
    std::vector<std::unique_ptr<Expr>> args;
    int symbol = -1;
    int field = -1;
    int enumId = -1;
    int variant = -1;
    std::int32_t discriminant = 0;
    std::vector<MatchExprArm> matchArms;
    bool exhaustive = false;
};

struct MatchExprArm {
    std::vector<Pattern> patterns;
    std::unique_ptr<Expr> body;
    bool isElse = false;
    SourceLoc loc;
};

inline const Expr* Pattern::compatExpr() const {
    static thread_local Expr compat;
    compat = Expr{};
    compat.enumId = enumId;
    compat.variant = variant;
    compat.discriminant = discriminant;
    compat.name = path;
    const auto dot = path.rfind('.');
    if (dot != std::string::npos) compat.name = path.substr(dot + 1);
    if (!malformed && !hasBindingList) {
        compat.kind = Expr::Kind::EnumValue;
        if (enumId >= 0) compat.type = Type::enumType(enumId, {});
    } else {
        compat.kind = Expr::Kind::EnumConstruct;
        if (enumId >= 0) compat.type = Type::payloadEnumType(enumId, {});
    }
    return &compat;
}

struct Stmt;
struct MatchArm {
    std::vector<Pattern> patterns;
    std::unique_ptr<Stmt> body;
    bool isElse = false;
    SourceLoc loc;
};

struct Stmt {
    enum class Kind { VarDecl, ExprStmt, Return, If, While, Break, Continue, Block, Match };
    Kind kind = Kind::Block;
    SourceLoc loc;
    bool isMut = false;
    bool unsafeBlock = false;
    bool exhaustive = false;
    Type declaredType = Type::Error;
    std::string name;
    int localSlot = -1;
    std::unique_ptr<Expr> expr;
    std::unique_ptr<Stmt> thenBranch;
    std::unique_ptr<Stmt> elseBranch;
    std::vector<std::unique_ptr<Stmt>> stmts;
    std::vector<MatchArm> arms;
};

struct Param {
    Type type = Type::Error;
    Mode mode = Mode::Value;
    std::string name;
    SourceLoc loc;
    int slot = -1;
};

struct StructField {
    Type type = Type::Error;
    std::string name;
    bool isPublic = false;
    SourceLoc loc;
    std::uint32_t offset = 0;
};

struct StructDef {
    std::string name;
    std::string namespaceName;
    std::vector<std::string> usings;
    bool isPublic = false;
    SourceLoc loc;
    std::vector<StructField> fields;
    std::uint32_t size = 0;
    std::uint32_t align = 1;
    int id = -1;
};

struct EnumVariant {
    std::string name;
    std::int32_t value = 0;
    bool hasExplicitValue = false;
    SourceLoc loc;
    std::vector<Type> payloadTypes;
    std::vector<std::uint32_t> payloadOffsets;
    bool hasPayloadList = false;
};

struct EnumDef {
    std::string name;
    std::string namespaceName;
    std::vector<std::string> usings;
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
};

struct Function {
    std::string name;
    std::string namespaceName;
    std::vector<std::string> usings;
    std::string linuxLibrary;
    std::string windowsLibrary;
    bool isPublic = false;
    bool isUnsafe = false;
    bool isExport = false;
    bool isMethod = false;
    bool mutatesReceiver = false;
    std::string ownerName;
    int ownerId = -1;
    Type returnType = Type::Error;
    std::vector<Param> params;
    std::unique_ptr<Stmt> body;
    SourceLoc loc;
    int localCount = 0;

    bool isExternal() const { return !linuxLibrary.empty(); }
    const std::string& linkName() const {
        if (linkedName_.empty()) {
            if (isMethod) {
                const std::string owner = namespaceName.empty() ? ownerName : namespaceName + "." + ownerName;
                linkedName_ = owner + "$" + name;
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

struct Program {
    std::string namespaceName;
    std::vector<std::string> usings;
    std::vector<std::unique_ptr<StructDef>> structs;
    std::vector<std::unique_ptr<EnumDef>> enums;
    std::vector<std::unique_ptr<Function>> functions;
};

}
