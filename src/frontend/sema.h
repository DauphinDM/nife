#pragma once

#include "frontend/ast.h"

#include <string>
#include <unordered_map>
#include <vector>

namespace nife {

class Sema {
public:
    Sema(Program& program, Diagnostics& diagnostics, bool shared = false);

    bool analyze();

private:
    struct LocalInfo {
        Type type = Type::Error;
        bool isMutable = false;
        int slot = -1;
        Mode mode = Mode::Value;
        bool moved = false;
    };

    struct CallLookup {
        int ctorId = -1;
        int enumId = -1;
        std::string target;
        bool inaccessible = false;
        bool ctorPrivate = false;
        bool enumPrivate = false;
        bool ambiguous = false;
    };

    struct EnumLookup {
        enum class Status { NotFound, Found, Private, Ambiguous };
        Status status = Status::NotFound;
        int enumId = -1;
    };

    struct EnumValueLookup {
        enum class Status { NotEnumPath, Found, UnknownVariant, Private, Ambiguous, EnumType };
        Status status = Status::NotEnumPath;
        int enumId = -1;
        int variant = -1;
        std::int32_t discriminant = 0;
        std::string enumName;
        std::string variantName;
    };

    void checkFunction(Function& fn);
    void checkStmt(Stmt& stmt, Function& fn);
    Type checkExpr(Expr& expr, Type expected);
    CallLookup lookupCall(const std::string& name, const Function& caller) const;
    Type checkCall(Expr& expr);
    Type checkMethodCall(Expr& expr);
    Type checkConstruct(Expr& expr);
    EnumLookup lookupEnumName(const std::string& name, const std::string& namespaceName,
                              const std::vector<std::string>& usings) const;
    bool enumPathRootIsValue(const Expr& expr) const;
    EnumValueLookup lookupEnumValueExpr(const Expr& expr) const;
    EnumValueLookup lookupEnumPath(const std::string& path, const std::string& namespaceName,
                                   const std::vector<std::string>& usings) const;
    void applyEnumValue(Expr& expr, int enumId, int variant) const;
    Type enumTypeFor(int enumId) const;
    void validateEnums();
    void resolveEnumPayloads();
    void checkMatch(Stmt& stmt, Function& fn);
    void checkMatchArmPatterns(std::vector<Pattern>& patterns, const EnumDef* def,
                               const Type& scrutineeType, std::vector<char>& covered,
                               bool seenElse);
    Type checkMatchExpr(Expr& expr, Type expected);
    Type checkIndex(Expr& expr);
    bool rewriteImplicitField(Expr& expr);
    Type resolveType(Type type, const std::string& namespaceName,
                     const std::vector<std::string>& usings, SourceLoc loc);
    void resolveStructsAndLayout();
    void resolveFunctionSignatures();
    std::uint32_t valueSize(const Type& type) const;
    int valueSlots(const Type& type) const;
    bool computeStructLayout(StructDef& def, std::vector<int>& state,
                             std::vector<std::pair<bool, int>>& active);
    bool computeEnumLayout(EnumDef& def, std::vector<int>& state,
                           std::vector<std::pair<bool, int>>& active);
    bool cycleInvolvesEnum(const std::pair<bool, int>& target,
                           const std::vector<std::pair<bool, int>>& active) const;
    bool checkNumericStructFields(int structId, const std::string& prefix,
                                  std::vector<int>& active, std::vector<char>& valid,
                                  std::string& reason) const;
    bool checkNumericStruct(const Type& type, std::string& reason) const;
    void checkBorrow(const Expr& arg);
    void checkArgument(Expr& arg, bool hasParam, Type paramType, Mode paramMode,
                       const std::string& callee, std::unordered_map<int, Mode>& borrows);
    void checkOwner(Expr& expr, bool returning);
    Type finishType(Expr& expr, Type actual, Type expected, SourceLoc loc);
    Type checkPair(Expr& a, Expr& b, Type expected);
    const LocalInfo* findLocal(const std::string& name) const;
    bool checkIntLiteralRange(const Expr& expr, Type target, bool negated);
    bool alwaysReturns(const Stmt& stmt) const;

    Program& program_;
    Diagnostics& diags_;
    const Function* currentFunction_ = nullptr;
    std::unordered_map<std::string, int> structs_;
    std::unordered_map<std::string, int> enums_;
    std::unordered_map<std::string, int> functions_;
    std::unordered_map<std::string, int> methods_;
    std::vector<std::unordered_map<std::string, LocalInfo>> scopes_;
    int currentLocalCount_ = 0;
    int loopDepth_ = 0;
    int unsafeDepth_ = 0;
    int mainIndex_ = -1;
    bool shared_ = false;
};

}
