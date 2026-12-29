#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "frontend/sema.h"
#include "support/diagnostics.h"

#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace nife;

namespace {

int failures = 0;

void check(bool condition, const std::string& what) {
    if (!condition) {
        std::cerr << "FAIL: " << what << '\n';
        ++failures;
    }
}

void checkEq(std::uint64_t actual, std::uint64_t expected, const std::string& what) {
    if (actual != expected) {
        std::cerr << "FAIL: " << what << " (got " << actual << ", expected " << expected << ")\n";
        ++failures;
    }
}

Program analyze(const std::string& source, Diagnostics& diags) {
    Lexer lexer(source, diags);
    auto tokens = lexer.lex();
    Parser parser(std::move(tokens), diags);
    Program program = parser.parse();
    if (!diags.hasErrors()) {
        Sema sema(program, diags, false);
        sema.analyze();
    }
    return program;
}

Program analyzeFiles(std::initializer_list<std::string_view> sources, Diagnostics& diags) {
    Program program;
    for (const std::string_view source : sources) {
        const std::string text(source);
        Lexer lexer(text, diags);
        auto tokens = lexer.lex();
        if (diags.hasErrors()) break;
        Parser parser(std::move(tokens), diags);
        Program part = parser.parse();
        if (diags.hasErrors()) break;
        for (auto& def : part.structs) program.structs.push_back(std::move(def));
        for (auto& fn : part.functions) program.functions.push_back(std::move(fn));
    }
    if (!diags.hasErrors()) {
        Sema sema(program, diags, false);
        sema.analyze();
    }
    return program;
}

bool hasCode(const Diagnostics& diags, std::string_view code) {
    for (const auto& d : diags.items()) {
        if (d.code == code) return true;
    }
    return false;
}

int structIndex(const Program& program, std::string_view name) {
    for (std::size_t i = 0; i < program.structs.size(); ++i) {
        if (program.structs[i] && program.structs[i]->name == name) return static_cast<int>(i);
    }
    return -1;
}

const Function* findMethod(const Program& program, std::string_view owner, std::string_view name) {
    for (const auto& fn : program.functions) {
        if (fn && fn->isMethod && fn->ownerName == owner && fn->name == name) return fn.get();
    }
    return nullptr;
}

const Function* findFree(const Program& program, std::string_view name) {
    for (const auto& fn : program.functions) {
        if (fn && !fn->isMethod && fn->name == name) return fn.get();
    }
    return nullptr;
}

int functionIndex(const Program& program, const Function* target) {
    for (std::size_t i = 0; i < program.functions.size(); ++i) {
        if (program.functions[i].get() == target) return static_cast<int>(i);
    }
    return -1;
}

const Expr* varInit(const Function& fn, std::string_view name) {
    if (!fn.body) return nullptr;
    for (const auto& stmt : fn.body->stmts) {
        if (stmt && stmt->kind == Stmt::Kind::VarDecl && stmt->name == name) return stmt->expr.get();
    }
    return nullptr;
}

int varSlot(const Function& fn, std::string_view name) {
    if (!fn.body) return -1;
    for (const auto& stmt : fn.body->stmts) {
        if (stmt && stmt->kind == Stmt::Kind::VarDecl && stmt->name == name) return stmt->localSlot;
    }
    return -1;
}

const Expr* returnExpr(const Function& fn) {
    if (!fn.body) return nullptr;
    for (const auto& stmt : fn.body->stmts) {
        if (stmt && stmt->kind == Stmt::Kind::Return) return stmt->expr.get();
    }
    return nullptr;
}

std::vector<const Expr*> exprStatements(const Function& fn) {
    std::vector<const Expr*> result;
    if (!fn.body) return result;
    for (const auto& stmt : fn.body->stmts) {
        if (stmt && stmt->kind == Stmt::Kind::ExprStmt && stmt->expr) result.push_back(stmt->expr.get());
    }
    return result;
}

void expectCode(const std::string& label, const std::string& source, std::string_view code) {
    Diagnostics diags;
    analyze(source, diags);
    check(hasCode(diags, code), label + " should report " + std::string(code));
}

} // namespace

int main() {
    const std::string metadataSource = R"(
namespace Meta;
using std;

public struct Point {
    public i32 X;
    public i32 Y;
    public i32 Sum() => this.X + this.Y;
    public mut void Shift(i32 dx) {
        this.X = this.X + dx;
    }
    private i32 Secret(in Point other, i32 k) => X + other.X + k;
}
public struct Other { public i32 V; public i32 Sum() => V; }
public i32 FreeSum(Point p) => p.X + p.Y;
public i32 Main() {
    mut Point p = Point(1, 2);
    p.Shift(3);
    return p.Sum() + FreeSum(p);
}
)";
    Diagnostics metadataDiags;
    Program metadata = analyze(metadataSource, metadataDiags);
    check(!metadataDiags.hasErrors(), "method metadata source should analyze cleanly");
    if (!metadataDiags.hasErrors()) {
        const int pointId = structIndex(metadata, "Point");
        const Function* sum = findMethod(metadata, "Point", "Sum");
        const Function* shift = findMethod(metadata, "Point", "Shift");
        const Function* secret = findMethod(metadata, "Point", "Secret");
        const Function* otherSum = findMethod(metadata, "Other", "Sum");
        const Function* freeSum = findFree(metadata, "FreeSum");
        const Function* mainFn = findFree(metadata, "Main");
        check(pointId >= 0, "Point struct present");
        check(sum && shift && secret && otherSum && freeSum && mainFn, "all functions present");
        if (sum && shift && secret && otherSum && freeSum) {
            check(sum->isMethod, "Sum isMethod");
            check(!sum->mutatesReceiver, "Sum mutatesReceiver false");
            check(sum->ownerName == "Point", "Sum ownerName");
            checkEq(static_cast<std::uint64_t>(sum->ownerId),
                    static_cast<std::uint64_t>(pointId), "Sum ownerId");
            checkEq(sum->params.size(), 1, "Sum hidden receiver parameter count");
            if (!sum->params.empty()) {
                const Param& receiver = sum->params.front();
                check(receiver.name == "this", "Sum hidden receiver name");
                check(receiver.mode == Mode::In, "Sum hidden receiver mode In");
                check(receiver.type.isAggregate(), "Sum receiver type aggregate");
                checkEq(static_cast<std::uint64_t>(receiver.type.structId),
                        static_cast<std::uint64_t>(pointId), "Sum receiver type structId");
                check(receiver.type.name == "Point", "Sum receiver type name");
                checkEq(static_cast<std::uint64_t>(receiver.slot), 0, "Sum receiver slot");
            }
            check(sum->returnType == Type::I32, "Sum return type i32");
            check(sum->linkName() == "Meta.Point$Sum", "Sum mangled link name");

            check(shift->isMethod, "Shift isMethod");
            check(shift->mutatesReceiver, "Shift mutatesReceiver true");
            check(shift->returnType == Type::Void, "Shift return type void");
            check(shift->isPublic, "Shift is public");
            checkEq(shift->params.size(), 2, "Shift parameter count");
            if (shift->params.size() == 2) {
                const Param& receiver = shift->params[0];
                const Param& dx = shift->params[1];
                check(receiver.name == "this", "Shift receiver name");
                check(receiver.mode == Mode::Ref, "Shift receiver mode Ref");
                check(receiver.type.name == "Point", "Shift receiver type");
                check(dx.name == "dx", "Shift explicit param name");
                check(dx.mode == Mode::Value, "Shift explicit param mode Value");
                check(dx.type == Type::I32, "Shift explicit param type i32");
                checkEq(static_cast<std::uint64_t>(dx.slot), 1, "Shift explicit param slot");
            }
            check(shift->linkName() == "Meta.Point$Shift", "Shift mangled link name");

            check(!secret->isPublic, "Secret is private");
            check(secret->isMethod, "Secret isMethod");
            check(!secret->mutatesReceiver, "Secret mutatesReceiver false");
            checkEq(secret->params.size(), 3, "Secret parameter count");
            if (secret->params.size() == 3) {
                check(secret->params[0].mode == Mode::In, "Secret receiver mode In");
                check(secret->params[1].name == "other", "Secret explicit in param name");
                check(secret->params[1].mode == Mode::In, "Secret explicit in param mode");
                check(secret->params[1].type.isAggregate(), "Secret explicit in param aggregate");
                checkEq(static_cast<std::uint64_t>(secret->params[1].type.structId),
                        static_cast<std::uint64_t>(pointId), "Secret explicit in param structId");
                check(secret->params[2].name == "k", "Secret explicit scalar param name");
                check(secret->params[2].mode == Mode::Value, "Secret scalar mode Value");
                check(secret->params[2].type == Type::I32, "Secret scalar type i32");
            }
            check(secret->linkName() == "Meta.Point$Secret", "Secret mangled link name");

            check(otherSum->isMethod, "Other.Sum isMethod");
            check(otherSum->linkName() == "Meta.Other$Sum", "Other.Sum mangled link name");
            check(sum->linkName() != otherSum->linkName(), "same method name on structs has distinct link names");
            check(otherSum->linkName() != secret->linkName(), "different owner methods have distinct link names");
            const std::string freeLink = freeSum->linkName();
            check(!freeSum->isMethod, "FreeSum is not a method");
            check(freeLink == "Meta.FreeSum", "FreeSum link name");
            check(freeLink.find('$') == std::string::npos, "free function link name has no method separator");
            check(freeLink != sum->linkName() && freeLink != otherSum->linkName() &&
                  freeLink != shift->linkName() && freeLink != secret->linkName(),
                  "method link names cannot collide with free function");
        }
        check(functionIndex(metadata, mainFn) >= 0, "Main function index present");
    }

    Diagnostics methodMainDiags;
    analyze(R"(
namespace Entry;
public struct P {
    public i32 X;
    public i32 Main() => X;
}
)", methodMainDiags);
    check(hasCode(methodMainDiags, "E0350"), "method named Main is not selected as entry point");
    Diagnostics bothMainDiags;
    analyze(R"(
namespace Entry;
public struct P {
    public i32 X;
    public i32 Main() => X;
}
public i32 Main() {
    P p = P(1);
    return p.Main();
}
)", bothMainDiags);
    check(!bothMainDiags.hasErrors(), "struct method Main coexists with free entry point Main");

    const std::string rewriteSource = R"(
namespace Rewrite;
using std;

public struct P {
    public i32 X;
    public i32 Get() => X;
    public mut void Set(i32 v) { X = v; }
    public i32 TakeIn(in P o) => X + o.X;
}
public struct Box { public P Min; }
public i32 Main() {
    mut P p = P(4);
    P q = P(5);
    mut Box b = Box(P(6));
    i32 a = p.Get();
    i32 c = q.Get();
    p.Set(7);
    i32 d = b.Min.Get();
    b.Min.Set(8);
    i32 e = p.TakeIn(in q);
    return a + c + d + e;
}
)";
    Diagnostics rewriteDiags;
    Program rewrite = analyze(rewriteSource, rewriteDiags);
    check(!rewriteDiags.hasErrors(), "method call rewrite source should analyze cleanly");
    if (!rewriteDiags.hasErrors()) {
        const Function* mainFn = findFree(rewrite, "Main");
        const Function* getMethod = findMethod(rewrite, "P", "Get");
        const Function* setMethod = findMethod(rewrite, "P", "Set");
        const Function* takeInMethod = findMethod(rewrite, "P", "TakeIn");
        check(mainFn && getMethod && setMethod && takeInMethod, "rewrite methods present");
        if (mainFn && getMethod && setMethod && takeInMethod) {
            const int pId = structIndex(rewrite, "P");
            const int getIndex = functionIndex(rewrite, getMethod);
            const int setIndex = functionIndex(rewrite, setMethod);
            const int takeInIndex = functionIndex(rewrite, takeInMethod);
            const int pSlot = varSlot(*mainFn, "p");
            const int qSlot = varSlot(*mainFn, "q");
            const Expr* aExpr = varInit(*mainFn, "a");
            const Expr* cExpr = varInit(*mainFn, "c");
            const Expr* dExpr = varInit(*mainFn, "d");
            const Expr* eExpr = varInit(*mainFn, "e");
            const std::vector<const Expr*> exprs = exprStatements(*mainFn);
            check(aExpr && cExpr && dExpr && eExpr && exprs.size() == 2, "rewrite expressions present");
            if (aExpr && cExpr && dExpr && eExpr && exprs.size() == 2) {
                check(aExpr->kind == Expr::Kind::Call, "p.Get() rewritten to Call");
                check(aExpr->symbol == getIndex, "p.Get() call symbol points to method");
                checkEq(aExpr->args.size(), 1, "p.Get() receiver-first arg count");
                if (!aExpr->args.empty()) {
                    const Expr& receiver = *aExpr->args[0];
                    check(receiver.kind == Expr::Kind::Var && receiver.name == "p", "p.Get() receiver is p");
                    check(receiver.mode == Mode::In, "p.Get() receiver mode In");
                    checkEq(static_cast<std::uint64_t>(receiver.symbol),
                            static_cast<std::uint64_t>(pSlot), "p.Get() receiver slot");
                    check(receiver.type.isAggregate() && receiver.type.structId == pId,
                          "p.Get() receiver type P");
                }
                check(cExpr->kind == Expr::Kind::Call && cExpr->symbol == getIndex,
                      "q.Get() rewritten to same method");
                check(cExpr->args.size() == 1 && cExpr->args[0]->mode == Mode::In,
                      "q.Get() receiver mode In");
                check(cExpr->args[0]->name == "q" && cExpr->args[0]->symbol == qSlot,
                      "q.Get() receiver is q");
                check(!getMethod->mutatesReceiver, "Get receiver is read-only");

                const Expr* setCall = exprs[0];
                check(setCall->kind == Expr::Kind::Call && setCall->symbol == setIndex,
                      "p.Set(7) rewritten to method Call");
                checkEq(setCall->args.size(), 2, "p.Set(7) receiver plus one argument");
                if (setCall->args.size() == 2) {
                    check(setCall->args[0]->kind == Expr::Kind::Var &&
                          setCall->args[0]->name == "p", "p.Set(7) receiver first");
                    check(setCall->args[0]->mode == Mode::Ref, "p.Set(7) receiver mode Ref");
                    check(setCall->args[0]->symbol == pSlot, "p.Set(7) receiver slot");
                    check(setCall->args[1]->kind == Expr::Kind::IntLit &&
                          setCall->args[1]->intValue == 7, "p.Set(7) explicit argument");
                    check(setCall->args[1]->mode == Mode::Value, "p.Set(7) argument mode Value");
                }
                check(setMethod->mutatesReceiver, "Set mutates receiver");

                check(dExpr->kind == Expr::Kind::Call && dExpr->symbol == getIndex,
                      "b.Min.Get() rewritten to use method");
                checkEq(dExpr->args.size(), 1, "b.Min.Get() arg count");
                if (dExpr->args.size() == 1) {
                    const Expr& receiver = *dExpr->args[0];
                    check(receiver.kind == Expr::Kind::Member && receiver.name == "Min",
                          "b.Min.Get() receiver is Member field");
                    checkEq(static_cast<std::uint64_t>(receiver.field), 0, "Box.Min field index");
                    check(receiver.a && receiver.a->kind == Expr::Kind::Var && receiver.a->name == "b",
                          "b.Min.Get() receiver root b");
                    check(receiver.mode == Mode::In, "b.Min.Get() receiver mode In");
                }

                const Expr* nestedSet = exprs[1];
                check(nestedSet->kind == Expr::Kind::Call && nestedSet->symbol == setIndex,
                      "b.Min.Set(8) rewritten to use method");
                checkEq(nestedSet->args.size(), 2, "b.Min.Set(8) arg count");
                if (nestedSet->args.size() == 2) {
                    check(nestedSet->args[0]->kind == Expr::Kind::Member &&
                          nestedSet->args[0]->name == "Min", "b.Min.Set(8) receiver Member");
                    check(nestedSet->args[0]->mode == Mode::Ref, "b.Min.Set(8) receiver mode Ref");
                    check(nestedSet->args[1]->intValue == 8, "b.Min.Set(8) explicit argument");
                }

                check(eExpr->kind == Expr::Kind::Call && eExpr->symbol == takeInIndex,
                      "p.TakeIn(in q) rewritten to method Call");
                checkEq(eExpr->args.size(), 2, "p.TakeIn(in q) arg count");
                if (eExpr->args.size() == 2) {
                    check(eExpr->args[0]->kind == Expr::Kind::Var && eExpr->args[0]->name == "p",
                          "TakeIn receiver first");
                    check(eExpr->args[0]->mode == Mode::In, "TakeIn receiver mode In");
                    check(eExpr->args[1]->kind == Expr::Kind::Var && eExpr->args[1]->name == "q",
                          "TakeIn explicit argument second");
                    check(eExpr->args[1]->mode == Mode::In, "TakeIn explicit argument mode In");
                    check(eExpr->args[1]->symbol == qSlot, "TakeIn explicit argument slot");
                }
                checkEq(takeInMethod->params.size(), 2, "TakeIn has receiver plus explicit param");
                if (takeInMethod->params.size() == 2) {
                    check(takeInMethod->params[0].mode == Mode::In, "TakeIn hidden receiver mode In");
                    check(takeInMethod->params[1].mode == Mode::In, "TakeIn explicit param mode In");
                }
            }
        }
    }

    const std::string implicitSource = R"(
namespace Implicit;
using std;

public struct Inner {
    public i32 X;
    public i32 Get() => X;
}
public struct P {
    public i32 X;
    public Inner In;
    public i32 Implicit() => X;
    public i32 Explicit() => this.X;
    public i32 InnerChain() => In.X;
    public i32 InnerCall() => In.Get();
    public i32 ShadowParam(i32 X) => X;
    public i32 LocalMix() {
        i32 X = 9;
        return X + this.X;
    }
    public mut void SetImplicit(i32 v) { X = v; }
    public mut void SetThis(i32 v) { this.X = v; }
}
public i32 Main() {
    P p = P(1, Inner(2));
    return p.Implicit();
}
)";
    Diagnostics implicitDiags;
    Program implicit = analyze(implicitSource, implicitDiags);
    check(!implicitDiags.hasErrors(), "implicit field source should analyze cleanly");
    if (!implicitDiags.hasErrors()) {
        const Function* implicitMethod = findMethod(implicit, "P", "Implicit");
        const Function* explicitMethod = findMethod(implicit, "P", "Explicit");
        const Function* innerChain = findMethod(implicit, "P", "InnerChain");
        const Function* innerCall = findMethod(implicit, "P", "InnerCall");
        const Function* shadowParam = findMethod(implicit, "P", "ShadowParam");
        const Function* localMix = findMethod(implicit, "P", "LocalMix");
        const Function* setImplicit = findMethod(implicit, "P", "SetImplicit");
        const Function* setThis = findMethod(implicit, "P", "SetThis");
        const Function* innerGet = findMethod(implicit, "Inner", "Get");
        check(implicitMethod && explicitMethod && innerChain && innerCall && shadowParam &&
              localMix && setImplicit && setThis && innerGet, "implicit methods present");
        if (implicitMethod && explicitMethod && innerChain && innerCall && shadowParam &&
            localMix && setImplicit && setThis && innerGet) {
            const Expr* implicitReturn = returnExpr(*implicitMethod);
            check(implicitReturn && implicitReturn->kind == Expr::Kind::Member &&
                  implicitReturn->name == "X" && implicitReturn->field == 0,
                  "implicit field read rewritten to Member X");
            if (implicitReturn && implicitReturn->a) {
                check(implicitReturn->a->kind == Expr::Kind::Var &&
                      implicitReturn->a->name == "this" &&
                      implicitReturn->a->symbol == 0,
                      "implicit field receiver normalized to this");
            }
            const Expr* explicitReturn = returnExpr(*explicitMethod);
            check(explicitReturn && explicitReturn->kind == Expr::Kind::Member &&
                  explicitReturn->name == "X" && explicitReturn->field == 0,
                  "explicit this.X is Member X");
            if (explicitReturn && explicitReturn->a) {
                check(explicitReturn->a->kind == Expr::Kind::Var &&
                      explicitReturn->a->name == "this" &&
                      explicitReturn->a->symbol == 0,
                      "explicit this field receiver is this");
            }

            const Expr* chainReturn = returnExpr(*innerChain);
            check(chainReturn && chainReturn->kind == Expr::Kind::Member &&
                  chainReturn->name == "X" && chainReturn->a &&
                  chainReturn->a->kind == Expr::Kind::Member &&
                  chainReturn->a->name == "In" && chainReturn->a->field == 1,
                  "implicit field-rooted chain In.X normalized");
            if (chainReturn && chainReturn->a && chainReturn->a->a) {
                check(chainReturn->a->a->kind == Expr::Kind::Var &&
                      chainReturn->a->a->name == "this",
                      "implicit field chain rooted at this");
            }

            const Expr* callReturn = returnExpr(*innerCall);
            const int innerGetIndex = functionIndex(implicit, innerGet);
            check(callReturn && callReturn->kind == Expr::Kind::Call &&
                  callReturn->symbol == innerGetIndex,
                  "implicit field-rooted method call rewritten to Call");
            check(callReturn && callReturn->args.size() == 1, "implicit method call has receiver argument");
            if (callReturn && callReturn->args.size() == 1) {
                const Expr& receiver = *callReturn->args[0];
                check(receiver.kind == Expr::Kind::Member && receiver.name == "In" &&
                      receiver.field == 1, "implicit method receiver is this.In");
                check(receiver.a && receiver.a->kind == Expr::Kind::Var &&
                      receiver.a->name == "this", "implicit method receiver rooted at this");
                check(receiver.mode == Mode::In, "implicit method receiver mode In");
            }
            const Expr* innerGetReturn = returnExpr(*innerGet);
            check(innerGetReturn && innerGetReturn->kind == Expr::Kind::Member &&
                  innerGetReturn->name == "X", "Inner.Get implicit field normalized");

            const Expr* paramReturn = returnExpr(*shadowParam);
            check(paramReturn && paramReturn->kind == Expr::Kind::Var &&
                  paramReturn->name == "X", "parameter shadows field as Var");
            checkEq(shadowParam->params.size(), 2, "ShadowParam receiver plus param");
            if (paramReturn && shadowParam->params.size() == 2) {
                checkEq(static_cast<std::uint64_t>(paramReturn->symbol),
                        static_cast<std::uint64_t>(shadowParam->params[1].slot),
                        "shadowing parameter resolution slot");
            }

            const Expr* localReturn = returnExpr(*localMix);
            const int localSlot = varSlot(*localMix, "X");
            check(localReturn && localReturn->kind == Expr::Kind::Binary,
                  "LocalMix returns binary expression");
            if (localReturn && localReturn->kind == Expr::Kind::Binary) {
                check(localReturn->a && localReturn->a->kind == Expr::Kind::Var &&
                      localReturn->a->name == "X", "local shadows field on left");
                check(localReturn->a && localReturn->a->symbol == localSlot &&
                      localReturn->a->symbol != 0, "local resolution slot excludes this");
                check(localReturn->b && localReturn->b->kind == Expr::Kind::Member &&
                      localReturn->b->name == "X" && localReturn->b->field == 0,
                      "explicit this.X remains field on right");
            }

            const std::vector<const Expr*> setCalls = exprStatements(*setImplicit);
            check(setCalls.size() == 1 && setCalls[0]->kind == Expr::Kind::Assign,
                  "SetImplicit assignment present");
            if (!setCalls.empty() && setCalls[0]->kind == Expr::Kind::Assign) {
                const Expr& assign = *setCalls[0];
                check(assign.a && assign.a->kind == Expr::Kind::Member &&
                      assign.a->name == "X" && assign.a->field == 0,
                      "implicit assignment LHS rewritten to this.X");
                check(assign.a && assign.a->a && assign.a->a->kind == Expr::Kind::Var &&
                      assign.a->a->name == "this", "implicit assignment LHS rooted at this");
                check(assign.b && assign.b->kind == Expr::Kind::Var &&
                      assign.b->name == "v", "implicit assignment RHS uses explicit param");
            }
            const std::vector<const Expr*> setThisCalls = exprStatements(*setThis);
            check(setThisCalls.size() == 1 && setThisCalls[0]->kind == Expr::Kind::Assign &&
                  setThisCalls[0]->a && setThisCalls[0]->a->kind == Expr::Kind::Member &&
                  setThisCalls[0]->a->field == 0,
                  "explicit this.X assignment remains field Member");
        }
    }

    expectCode("this expression outside method",
               "namespace Bad; public i32 Main() { return this; }", "E0401");
    expectCode("this assignment outside method",
               "namespace Bad; public i32 Main() { this = 1; return 0; }", "E0401");
    expectCode("duplicate method",
               "namespace Bad; public struct P { public i32 X; public i32 Get() => X; "
               "private i32 Get() => X; } public i32 Main() => 0;", "E0402");
    expectCode("method collides with field",
               "namespace Bad; public struct P { public i32 X; public i32 X() => 1; } "
               "public i32 Main() => 0;", "E0402");
    expectCode("unknown method",
               "namespace Bad; public struct P { public i32 X; public i32 Get() => X; } "
               "public i32 Main() { P p = P(1); return p.Missing(); }", "E0403");
    expectCode("mut method on immutable local",
               "namespace Bad; public struct P { public i32 X; public mut void Set(i32 v) { X = v; } } "
               "public i32 Main() { P p = P(1); p.Set(2); return p.X; }", "E0405");
    expectCode("mut method on in parameter",
               "namespace Bad; public struct P { public i32 X; public mut void Set(i32 v) { X = v; } } "
               "private i32 Read(in P p) { p.Set(2); return p.X; } public i32 Main() => 0;", "E0405");
    expectCode("mut method on immutable nested field",
               "namespace Bad; public struct P { public i32 X; public mut void Set(i32 v) { X = v; } } "
               "public struct R { public P Min; } public i32 Main() { R r = R(P(1)); r.Min.Set(2); return 0; }",
               "E0405");
    {
        Diagnostics diags;
        analyze("namespace Good; public struct P { public i32 X; public i32 Get() => X; } "
                "private P Make() => P(1); public i32 Main() => Make().Get();", diags);
        check(!diags.hasErrors(), "read-only method on rvalue Copy struct should analyze cleanly");
    }
    expectCode("mut method on rvalue receiver",
               "namespace Bad; public struct P { public i32 X; public mut void Set(i32 v) { X = v; } } "
               "private P Make() => P(1); public i32 Main() { Make().Set(2); return 0; }", "E0406");
    {
        Diagnostics diags;
        analyze("namespace Bad; public struct P { public i32 X; } "
                "private P Make() => P(1); public i32 Main() => Make().X;", diags);
        check(!diags.hasErrors(), "rvalue Copy field read should analyze cleanly");
    }
    expectCode("rvalue owned field access remains E0328",
               "namespace Bad; using std; public struct P { public buffer Data; public i32 X; } "
               "private P Make() => P(Buffer.New(4), 1); public i32 Main() => Make().X;", "E0328");
    expectCode("read-only method field assignment",
               "namespace Bad; public struct P { public i32 X; public i32 Bad() { X = 2; return X; } } "
               "public i32 Main() => 0;", "E0407");
    expectCode("read-only method receiver assignment",
               "namespace Bad; public struct P { public i32 X; public i32 Bad() { this = P(2); return X; } } "
               "public i32 Main() => 0;", "E0407");
    expectCode("invalid method modifier",
               "namespace Bad; public struct P { public i32 X; export i32 Get() => X; } "
               "public i32 Main() => 0;", "E0408");
    expectCode("mut field modifier",
               "namespace Bad; public struct P { mut i32 X; } public i32 Main() => 0;", "E0408");
    expectCode("duplicate mut modifier",
               "namespace Bad; public struct P { public i32 X; public mut mut i32 Get() => X; } "
               "public i32 Main() => 0;", "E0408");
    expectCode("borrow conflict receiver and ref argument",
               "namespace Bad; public struct P { public i32 X; "
               "public mut void Combine(ref P o) { X = X + o.X; } } "
               "public i32 Main() { mut P p = P(1); p.Combine(ref p); return p.X; }", "E0363");
    expectCode("borrow conflict mut receiver and in argument",
               "namespace Bad; public struct P { public i32 X; public mut void Mix(in P o) { X = X + o.X; } } "
               "public i32 Main() { mut P p = P(1); p.Mix(in p); return p.X; }", "E0363");
    expectCode("method arity excludes hidden receiver",
               "namespace Bad; public struct P { public i32 X; public i32 Add(i32 d) => X + d; } "
               "public i32 Main() { P p = P(1); return p.Add(1, 2); }", "E0331");
    expectCode("method argument mode mismatch",
               "namespace Bad; public struct P { public i32 X; public i32 AddIn(in P o) => X + o.X; } "
               "public i32 Main() { mut P p = P(1); mut P q = P(2); return p.AddIn(ref q); }", "E0360");
    {
        Diagnostics fieldBorrowDiags;
        analyze("namespace Bad; public struct P { public i32 X; } "
                "private void Bump(ref i32 x) { x = x + 1; } "
                "public i32 Main() { mut P p = P(1); Bump(ref p.X); return 0; }",
                fieldBorrowDiags);
        check(!fieldBorrowDiags.hasErrors(), "explicit field borrow is allowed");
    }
    expectCode("bare method call is not implicit",
               "namespace Bad; public struct P { public i32 X; public i32 Sum() => X; } "
               "public i32 Main() { P p = P(1); return Sum(); }", "E0330");

    Diagnostics privateDiags;
    analyzeFiles({
        "namespace Lib; public struct P { public i32 X; private i32 Secret() => X; }",
        "namespace App; using Lib; public i32 Main() { P p = P(1); return p.Secret(); }",
    }, privateDiags);
    check(hasCode(privateDiags, "E0404"), "private method across namespaces should report E0404");

    Diagnostics privateOkDiags;
    Program privateOk = analyzeFiles({
        "namespace Lib; public struct P { public i32 X; private i32 Secret() => X + 1; }",
        "namespace Lib; public i32 Main() { P p = P(1); return p.Secret(); }",
    }, privateOkDiags);
    check(!privateOkDiags.hasErrors(), "private method is callable inside its namespace across files");
    check(findMethod(privateOk, "P", "Secret") != nullptr, "cross-file private method registered");

    if (failures != 0) {
        std::cerr << failures << " method unit check(s) failed\n";
        return 1;
    }
    return 0;
}
