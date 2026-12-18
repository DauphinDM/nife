#pragma once

#include "frontend/ast.h"

#include <string>
#include <unordered_map>
#include <vector>

namespace nife {

class Sema {
public:
    Sema(Program& program, Diagnostics& diagnostics);

    bool analyze();

private:
    struct LocalInfo {
        Type type = Type::Error;
        bool isMutable = false;
        int slot = -1;
    };

    void checkFunction(Function& fn);
    void checkStmt(Stmt& stmt, Function& fn);
    Type checkExpr(Expr& expr, Type expected);
    Type checkExprNoExpected(Expr& expr) { return checkExpr(expr, Type::Error); }
    Type finishType(Expr& expr, Type actual, Type expected, SourceLoc loc);
    Type checkIntegerPair(Expr& a, Expr& b, Type expected, SourceLoc loc, const char* opName);
    const LocalInfo* findLocal(const std::string& name) const;
    bool checkIntLiteralRange(const Expr& expr, Type target, bool negated);
    bool alwaysReturns(const Stmt& stmt) const;
    Type lookupLocal(const std::string& name, int* slot) const;

    Program& program_;
    Diagnostics& diags_;
    std::unordered_map<std::string, int> functions_;
    std::vector<std::unordered_map<std::string, LocalInfo>> scopes_;
    int currentLocalCount_ = 0;
    int loopDepth_ = 0;
    int mainIndex_ = -1;
};

}
