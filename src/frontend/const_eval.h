#pragma once

#include "frontend/ast.h"

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace nife {

struct ConstValue {
    Type type = Type::Error;
    std::uint64_t bits = 0;
    std::string text;
};

struct ConstLookup {
    enum class Status { NotFound, Found, Private, Ambiguous, UnknownQualified };
    Status status = Status::NotFound;
    int index = -1;
    std::string qualifiedName;
};

void materializeConstant(Expr& expr, const ConstValue& value);

class ConstEvaluator {
public:
    using TypeResolver = std::function<Type(Type, const std::string&,
                                           const std::vector<UsingDecl>&, SourceLoc)>;

    ConstEvaluator(Program& program, Diagnostics& diagnostics, TypeResolver resolver);

    void prepare();
    void evaluateAll();

    ConstLookup lookup(const std::string& path, const std::string& namespaceName,
                       const std::vector<UsingDecl>& usings) const;
    const ConstValue& value(int index) const;
    bool hasValue(int index) const;
    bool isConstantType(const Type& type) const;
    // Evaluates an i32 constant expression in an enum's namespace/usings without
    // reporting evaluator diagnostics; callers map failures to their own code.
    bool evaluateDiscriminant(const Expr& expr, const std::string& namespaceName,
                              const std::vector<UsingDecl>& usings, std::int32_t& out);
    // Quietly evaluates any constant expression of the expected type in a declaration context.
    bool evaluateConstant(const Expr& expr, Type expected, const std::string& namespaceName,
                          const std::vector<UsingDecl>& usings, ConstValue& out);
    // Evaluates with visible local constants (unqualified shadowed names take priority).
    bool evaluateConstant(const Expr& expr, Type expected, const std::string& namespaceName,
                          const std::vector<UsingDecl>& usings, ConstValue& out,
                          const std::unordered_map<std::string, ConstValue>* localConstants);

private:
    struct State {
        enum Kind : unsigned char { Unresolved, Visiting, Done, Failed };
        Kind kind = Unresolved;
    };

    bool evalDeclaration(int index);
    bool evalDependency(int index, SourceLoc loc);
    bool evalExpr(const Expr& expr, Type expected, ConstValue& out, bool traps,
                  const ConstDecl& context);
    bool evalReference(const std::string& path, const Expr& expr, Type expected,
                       ConstValue& out, bool traps, const ConstDecl& context,
                       bool memberAccess);
    bool evalPair(const Expr& a, const Expr& b, Type expected, ConstValue& av,
                  ConstValue& bv, bool traps, const ConstDecl& context);
    bool finish(ConstValue& out, Type expected, SourceLoc loc);
    bool finishError(SourceLoc loc, const std::string& code, const std::string& message);
    bool isNonConstantSymbol(const std::string& path, const std::string& namespaceName,
                             const std::vector<UsingDecl>& usings) const;
    bool namespaceKnown(const std::string& path) const;
    void addNamespace(const std::string& name);
    static std::string qualify(const std::string& ns, const std::string& name);

    Program& program_;
    Diagnostics& diagnostics_;
    TypeResolver resolver_;
    std::unordered_map<std::string, int> byName_;
    std::unordered_set<std::string> namespaces_;
    std::vector<State> states_;
    std::vector<ConstValue> values_;
    std::vector<unsigned char> valid_;
    std::vector<unsigned char> duplicate_;
    std::vector<unsigned char> typeOk_;
    bool quiet_ = false;
    const std::unordered_map<std::string, ConstValue>* activeLocals_ = nullptr;
};

}
