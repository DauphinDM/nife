#pragma once

#include "frontend/token.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace nife {

enum class Type { Error, Void, Bool, I32, I64, U32, U64 };

inline bool isInteger(Type t) { return t == Type::I32 || t == Type::I64 || t == Type::U32 || t == Type::U64; }
inline bool isSigned(Type t) { return t == Type::I32 || t == Type::I64; }
inline bool is64Bit(Type t) { return t == Type::I64 || t == Type::U64; }
inline int bitWidth(Type t) { return is64Bit(t) ? 64 : 32; }

inline const char* typeName(Type t) {
    switch (t) {
        case Type::Void: return "void";
        case Type::Bool: return "bool";
        case Type::I32: return "i32";
        case Type::I64: return "i64";
        case Type::U32: return "u32";
        case Type::U64: return "u64";
        default: return "<error>";
    }
}

struct Expr {
    enum class Kind { IntLit, BoolLit, Var, Unary, Binary, Assign, Call, Ternary };
    Kind kind = Kind::IntLit;
    SourceLoc loc;
    Type type = Type::Error;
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
};

struct Stmt {
    enum class Kind { VarDecl, ExprStmt, Return, If, While, Break, Continue, Block };
    Kind kind = Kind::Block;
    SourceLoc loc;
    bool isMut = false;
    Type declaredType = Type::Error;
    std::string name;
    int localSlot = -1;
    std::unique_ptr<Expr> expr;
    std::unique_ptr<Stmt> thenBranch;
    std::unique_ptr<Stmt> elseBranch;
    std::vector<std::unique_ptr<Stmt>> stmts;
};

struct Param {
    Type type = Type::Error;
    std::string name;
    SourceLoc loc;
    int slot = -1;
};

struct Function {
    std::string name;
    bool isPublic = false;
    Type returnType = Type::Error;
    std::vector<Param> params;
    std::unique_ptr<Stmt> body;
    SourceLoc loc;
    int localCount = 0;
};

struct Program {
    std::string namespaceName;
    std::vector<std::string> usings;
    std::vector<std::unique_ptr<Function>> functions;
};

}
