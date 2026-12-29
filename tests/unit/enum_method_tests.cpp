#include "codegen/codegen.h"
#include "codegen/target.h"
#include "frontend/generics.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "frontend/sema.h"
#include "machine/module.h"
#include "support/diagnostics.h"

#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <set>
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
        for (auto& def : part.enums) program.enums.push_back(std::move(def));
        for (auto& fn : part.functions) program.functions.push_back(std::move(fn));
        const int structTemplateBase = static_cast<int>(program.structTemplates.size());
        for (auto& def : part.structTemplates) {
            for (auto& method : def->methods) {
                if (method->ownerTemplateIndex >= 0) method->ownerTemplateIndex += structTemplateBase;
            }
            program.structTemplates.push_back(std::move(def));
        }
        const int enumTemplateBase = static_cast<int>(program.enumTemplates.size());
        for (auto& def : part.enumTemplates) {
            for (auto& method : def->methods) {
                if (method->ownerTemplateIndex >= 0) method->ownerTemplateIndex += enumTemplateBase;
            }
            program.enumTemplates.push_back(std::move(def));
        }
        for (auto& fn : part.functionTemplates) program.functionTemplates.push_back(std::move(fn));
    }
    if (!diags.hasErrors()) {
        Sema sema(program, diags, false);
        sema.analyze();
    }
    return program;
}

const Diagnostic* findDiagnostic(const Diagnostics& diags, std::string_view code) {
    for (const auto& d : diags.items()) {
        if (d.code == code) return &d;
    }
    return nullptr;
}

bool hasCode(const Diagnostics& diags, std::string_view code) {
    return findDiagnostic(diags, code) != nullptr;
}

void printErrors(const Diagnostics& diags) {
    for (const auto& d : diags.items()) {
        std::cerr << "  " << d.code << ": " << d.message << '\n';
    }
}

void expectClean(const std::string& label, const std::string& source) {
    Diagnostics diags;
    analyze(source, diags);
    check(!diags.hasErrors(), label + " should analyze cleanly");
    if (diags.hasErrors()) {
        std::cerr << "  in " << label << ":\n";
        printErrors(diags);
    }
}

void expectCode(const std::string& label, const std::string& source, std::string_view code) {
    Diagnostics diags;
    analyze(source, diags);
    check(hasCode(diags, code), label + " should report " + std::string(code));
}

void expectFileClean(const std::string& label, std::initializer_list<std::string_view> files) {
    Diagnostics diags;
    analyzeFiles(files, diags);
    check(!diags.hasErrors(), label + " should analyze cleanly");
    if (diags.hasErrors()) {
        std::cerr << "  in " << label << ":\n";
        printErrors(diags);
    }
}

void expectFileCode(const std::string& label, std::initializer_list<std::string_view> files,
                    std::string_view code) {
    Diagnostics diags;
    analyzeFiles(files, diags);
    check(hasCode(diags, code), label + " should report " + std::string(code));
}

int enumIndex(const Program& program, std::string_view name) {
    for (std::size_t i = 0; i < program.enums.size(); ++i) {
        if (program.enums[i] && program.enums[i]->name == name) return static_cast<int>(i);
    }
    return -1;
}

const EnumDef* enumNamed(const Program& program, std::string_view name) {
    const int index = enumIndex(program, name);
    return index < 0 ? nullptr : program.enums[static_cast<std::size_t>(index)].get();
}

const EnumDef* templateEnum(const Program& program, std::string_view name) {
    for (const auto& up : program.enumTemplates) {
        if (up && up->name == name) return up.get();
    }
    return nullptr;
}

int templateEnumIndex(const Program& program, std::string_view name) {
    for (std::size_t i = 0; i < program.enumTemplates.size(); ++i) {
        if (program.enumTemplates[i] && program.enumTemplates[i]->name == name) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

const EnumDef* concreteEnum(const Program& program, std::string_view name,
                            std::initializer_list<std::string_view> args) {
    for (const auto& up : program.enums) {
        if (!up || up->name != name || up->templateOrigin < 0 ||
            up->typeArgs.size() != args.size()) {
            continue;
        }
        std::size_t i = 0;
        bool match = true;
        for (const std::string_view arg : args) {
            if (typeName(up->typeArgs[i]) != arg) {
                match = false;
                break;
            }
            ++i;
        }
        if (match) return up.get();
    }
    return nullptr;
}

int structIndex(const Program& program, std::string_view name) {
    for (std::size_t i = 0; i < program.structs.size(); ++i) {
        if (program.structs[i] && program.structs[i]->name == name) return static_cast<int>(i);
    }
    return -1;
}

const StructDef* concreteStruct(const Program& program, std::string_view name,
                                std::initializer_list<std::string_view> args) {
    for (const auto& up : program.structs) {
        if (!up || up->name != name || up->templateOrigin < 0 ||
            up->typeArgs.size() != args.size()) {
            continue;
        }
        std::size_t i = 0;
        bool match = true;
        for (const std::string_view arg : args) {
            if (typeName(up->typeArgs[i]) != arg) {
                match = false;
                break;
            }
            ++i;
        }
        if (match) return up.get();
    }
    return nullptr;
}

const Function* findFree(const Program& program, std::string_view name) {
    for (const auto& fn : program.functions) {
        if (fn && !fn->isMethod && fn->name == name && fn->templateOrigin < 0) return fn.get();
    }
    return nullptr;
}

const Function* findMethod(const Program& program, std::string_view owner, std::string_view name) {
    for (const auto& fn : program.functions) {
        if (fn && fn->isMethod && fn->ownerName == owner && fn->name == name) return fn.get();
    }
    return nullptr;
}

const Function* methodClone(const Program& program, int ownerId, std::string_view name) {
    for (const auto& fn : program.functions) {
        if (fn && fn->isMethod && fn->ownerId == ownerId && fn->name == name) return fn.get();
    }
    return nullptr;
}

int countMethodClones(const Program& program, int ownerId, std::string_view name) {
    int count = 0;
    for (const auto& fn : program.functions) {
        if (fn && fn->isMethod && fn->ownerId == ownerId && fn->name == name) ++count;
    }
    return count;
}

int functionIndex(const Program& program, const Function* target) {
    for (std::size_t i = 0; i < program.functions.size(); ++i) {
        if (program.functions[i].get() == target) return static_cast<int>(i);
    }
    return -1;
}

const Function* functionByLinkName(const Program& program, std::string_view linkName) {
    for (const auto& fn : program.functions) {
        if (fn && fn->linkName() == linkName) return fn.get();
    }
    return nullptr;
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

void collectStmts(const Stmt& stmt, std::vector<const Stmt*>& out) {
    out.push_back(&stmt);
    for (const auto& child : stmt.stmts) {
        if (child) collectStmts(*child, out);
    }
    if (stmt.thenBranch) collectStmts(*stmt.thenBranch, out);
    if (stmt.elseBranch) collectStmts(*stmt.elseBranch, out);
    for (const auto& arm : stmt.arms) {
        if (arm.body) collectStmts(*arm.body, out);
    }
}

const Stmt* findStmt(const Function& fn, Stmt::Kind kind, std::size_t nth = 0) {
    if (!fn.body) return nullptr;
    std::vector<const Stmt*> stmts;
    collectStmts(*fn.body, stmts);
    std::size_t seen = 0;
    for (const Stmt* stmt : stmts) {
        if (stmt->kind != kind) continue;
        if (seen == nth) return stmt;
        ++seen;
    }
    return nullptr;
}

const Expr* findCallBySymbolInExpr(const Expr& expr, int symbol) {
    if (expr.kind == Expr::Kind::Call && expr.symbol == symbol) return &expr;
    if (expr.a) {
        if (const Expr* found = findCallBySymbolInExpr(*expr.a, symbol)) return found;
    }
    if (expr.b) {
        if (const Expr* found = findCallBySymbolInExpr(*expr.b, symbol)) return found;
    }
    if (expr.c) {
        if (const Expr* found = findCallBySymbolInExpr(*expr.c, symbol)) return found;
    }
    for (const auto& arg : expr.args) {
        if (arg) {
            if (const Expr* found = findCallBySymbolInExpr(*arg, symbol)) return found;
        }
    }
    for (const auto& arm : expr.matchArms) {
        if (arm.guard) {
            if (const Expr* found = findCallBySymbolInExpr(*arm.guard, symbol)) return found;
        }
        if (arm.body) {
            if (const Expr* found = findCallBySymbolInExpr(*arm.body, symbol)) return found;
        }
    }
    return nullptr;
}

const Expr* findCallBySymbolInStmt(const Stmt& stmt, int symbol) {
    if (stmt.expr) {
        if (const Expr* found = findCallBySymbolInExpr(*stmt.expr, symbol)) return found;
    }
    for (const auto& child : stmt.stmts) {
        if (child) {
            if (const Expr* found = findCallBySymbolInStmt(*child, symbol)) return found;
        }
    }
    if (stmt.thenBranch) {
        if (const Expr* found = findCallBySymbolInStmt(*stmt.thenBranch, symbol)) return found;
    }
    if (stmt.elseBranch) {
        if (const Expr* found = findCallBySymbolInStmt(*stmt.elseBranch, symbol)) return found;
    }
    for (const auto& arm : stmt.arms) {
        if (arm.guard) {
            if (const Expr* found = findCallBySymbolInExpr(*arm.guard, symbol)) return found;
        }
        if (arm.body) {
            if (const Expr* found = findCallBySymbolInStmt(*arm.body, symbol)) return found;
        }
    }
    return nullptr;
}

const Expr* findGuardVar(const Expr& expr, std::string_view name) {
    if (expr.kind == Expr::Kind::Var && expr.name == name) return &expr;
    if (expr.a) {
        if (const Expr* found = findGuardVar(*expr.a, name)) return found;
    }
    if (expr.b) {
        if (const Expr* found = findGuardVar(*expr.b, name)) return found;
    }
    if (expr.c) {
        if (const Expr* found = findGuardVar(*expr.c, name)) return found;
    }
    for (const auto& arg : expr.args) {
        if (arg) {
            if (const Expr* found = findGuardVar(*arg, name)) return found;
        }
    }
    for (const auto& arm : expr.matchArms) {
        if (arm.guard) {
            if (const Expr* found = findGuardVar(*arm.guard, name)) return found;
        }
        if (arm.body) {
            if (const Expr* found = findGuardVar(*arm.body, name)) return found;
        }
    }
    return nullptr;
}

const Expr* returnedMatchInFunction(const Function* fn) {
    if (!fn || !fn->body || fn->body->stmts.empty()) return nullptr;
    const Stmt* ret = fn->body->stmts[0].get();
    if (!ret || ret->kind != Stmt::Kind::Return || !ret->expr ||
        ret->expr->kind != Expr::Kind::Match) {
        return nullptr;
    }
    return ret->expr.get();
}

const Expr* findThisAssignmentInExpr(const Expr& expr) {
    if (expr.kind == Expr::Kind::Assign && expr.a && expr.a->kind == Expr::Kind::Var &&
        expr.a->name == "this") {
        return &expr;
    }
    if (expr.a) {
        if (const Expr* found = findThisAssignmentInExpr(*expr.a)) return found;
    }
    if (expr.b) {
        if (const Expr* found = findThisAssignmentInExpr(*expr.b)) return found;
    }
    if (expr.c) {
        if (const Expr* found = findThisAssignmentInExpr(*expr.c)) return found;
    }
    for (const auto& arg : expr.args) {
        if (arg) {
            if (const Expr* found = findThisAssignmentInExpr(*arg)) return found;
        }
    }
    for (const auto& arm : expr.matchArms) {
        if (arm.guard) {
            if (const Expr* found = findThisAssignmentInExpr(*arm.guard)) return found;
        }
        if (arm.body) {
            if (const Expr* found = findThisAssignmentInExpr(*arm.body)) return found;
        }
    }
    return nullptr;
}

const Expr* findThisAssignmentInStmt(const Stmt& stmt) {
    if (stmt.expr) {
        if (const Expr* found = findThisAssignmentInExpr(*stmt.expr)) return found;
    }
    for (const auto& child : stmt.stmts) {
        if (child) {
            if (const Expr* found = findThisAssignmentInStmt(*child)) return found;
        }
    }
    if (stmt.thenBranch) {
        if (const Expr* found = findThisAssignmentInStmt(*stmt.thenBranch)) return found;
    }
    if (stmt.elseBranch) {
        if (const Expr* found = findThisAssignmentInStmt(*stmt.elseBranch)) return found;
    }
    for (const auto& arm : stmt.arms) {
        if (arm.guard) {
            if (const Expr* found = findThisAssignmentInExpr(*arm.guard)) return found;
        }
        if (arm.body) {
            if (const Expr* found = findThisAssignmentInStmt(*arm.body)) return found;
        }
    }
    return nullptr;
}

std::set<std::string> codegenSymbols(const Program& program, Target target, bool shared,
                                     const std::string& label,
                                     std::vector<std::string>* exports = nullptr) {
    Diagnostics diags;
    Codegen codegen(program, diags, target, shared);
    const MachineModule module = codegen.generate();
    check(!diags.hasErrors(), label + " codegen clean");
    if (diags.hasErrors()) printErrors(diags);
    if (exports) {
        exports->clear();
        for (const auto& entry : module.exports) exports->push_back(entry.name);
    }
    std::set<std::string> symbols;
    for (const auto& symbol : module.symbols) symbols.insert(symbol.name);
    return symbols;
}

void testConcreteMetadataAndParsing() {
    const std::string source = R"(
namespace Meta;
using std;

public enum Option<T> { None, Some(T) }
public enum Color {
    Red, Green = 5, Blue,
    public i32 Code() => match (this) {
        Color.Red => 0,
        Color.Green => 5,
        else => 6,
    };
    public mut void Set(Color c) { this = c; }
    private i32 Secret(i32 k) => this.Code() + k;
    public i32 Via(i32 k) => this.Secret(k);
    public Color Pass() => this;
    public i32 TakeIn(in Color other) => this.Code() + other.Code();
    public mut void Swap(ref Color other) {
        Color tmp = this;
        this = other;
        other = tmp;
    }
    public Option<Option<i32>> Nested() => Option::<Option<i32>>.Some(Option::<i32>.None);
    public Meta.Result NextResult() => Meta.Result.None;
}
public enum Result {
    public i32 Score() => 0;
    None,
    public mut void Clear() { this = Result.None; }
}
public enum Weird {
    public i32 A() => 1;
    First,
    public i32 B() { return 2; }
    Second,
    public i32 C() => 3;
}
public i32 Main() {
    mut Color c = Color.Red;
    c.Set(Color.Green);
    mut Result r = Result.None;
    r.Clear();
    return c.Code() + r.Score();
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "scalar enum method metadata source analyzes cleanly");
    if (diags.hasErrors()) {
        printErrors(diags);
        return;
    }
    const int colorId = enumIndex(program, "Color");
    const int resultId = enumIndex(program, "Result");
    const int weirdId = enumIndex(program, "Weird");
    const EnumDef* color = enumNamed(program, "Color");
    const EnumDef* result = enumNamed(program, "Result");
    const EnumDef* weird = enumNamed(program, "Weird");
    check(color && result && weird && colorId == 0 && resultId == 1 && weirdId == 2,
          "concrete enum declarations and ids");
    if (!(color && result && weird)) return;

    check(color->methods.empty() && result->methods.empty() && weird->methods.empty(),
          "concrete enums keep methods out of template storage");
    checkEq(color->variants.size(), 3, "Color variants unchanged by methods");
    checkEq(result->variants.size(), 1, "Result variant after method");
    checkEq(weird->variants.size(), 2, "Weird variants around methods");

    const Function* code = findMethod(program, "Color", "Code");
    const Function* set = findMethod(program, "Color", "Set");
    const Function* secret = findMethod(program, "Color", "Secret");
    const Function* via = findMethod(program, "Color", "Via");
    const Function* pass = findMethod(program, "Color", "Pass");
    const Function* takeIn = findMethod(program, "Color", "TakeIn");
    const Function* swap = findMethod(program, "Color", "Swap");
    const Function* nested = findMethod(program, "Color", "Nested");
    const Function* nextResult = findMethod(program, "Color", "NextResult");
    check(code && set && secret && via && pass && takeIn && swap && nested && nextResult,
          "Color methods registered as program functions");
    if (!(code && set && secret && via && pass && takeIn && swap && nested && nextResult)) return;

    check(code->isMethod && code->ownerIsEnum && code->isPublic && !code->mutatesReceiver,
          "Code owner/visibility/mut flags");
    check(code->ownerName == "Color" && code->ownerId == colorId,
          "Code owner metadata");
    checkEq(code->params.size(), 1, "Code hidden receiver only");
    if (code->params.size() == 1) {
        check(code->params[0].name == "this" && code->params[0].mode == Mode::In,
              "Code hidden receiver In this");
        check(code->params[0].type.kind == Type::Kind::Enum &&
                  code->params[0].type.enumId == colorId &&
                  code->params[0].type.name == "Color",
              "Code receiver concrete scalar enum type");
        checkEq(static_cast<std::uint64_t>(code->params[0].slot), 0, "Code receiver slot 0");
    }
    check(code->returnType == Type::I32, "Code return type i32");
    check(code->linkName() == "Meta.Color$Code", "Code link name Meta.Color$Code");
    const Expr* codeMatch = returnedMatchInFunction(code);
    check(codeMatch && codeMatch->matchArms.size() == 3 && codeMatch->exhaustive &&
              codeMatch->type == Type::I32,
          "Code expression body match(this)");
    if (codeMatch) {
        check(codeMatch->a && codeMatch->a->kind == Expr::Kind::Var &&
                  codeMatch->a->name == "this" && codeMatch->a->symbol == 0,
              "Code match scrutinee reads hidden this slot");
    }

    check(set->mutatesReceiver && set->isPublic && set->ownerIsEnum, "Set mut enum method flags");
    checkEq(set->params.size(), 2, "Set receiver plus explicit parameter");
    if (set->params.size() == 2) {
        check(set->params[0].name == "this" && set->params[0].mode == Mode::Ref,
              "Set hidden receiver Ref");
        check(set->params[1].name == "c" && set->params[1].mode == Mode::Value &&
                  set->params[1].type.kind == Type::Kind::Enum &&
                  set->params[1].type.enumId == colorId,
              "Set explicit enum parameter by value");
    }
    check(set->linkName() == "Meta.Color$Set", "Set link name");
    const Expr* setAssign = set->body ? findThisAssignmentInStmt(*set->body) : nullptr;
    check(setAssign && setAssign->b && setAssign->b->kind == Expr::Kind::Var &&
              setAssign->b->name == "c",
          "Set assigns parameter to this");

    check(!secret->isPublic && secret->isMethod && secret->ownerIsEnum,
          "Secret default private enum method");
    checkEq(secret->params.size(), 2, "Secret receiver plus k");
    if (secret->params.size() == 2) {
        check(secret->params[0].mode == Mode::In, "Secret receiver In");
        check(secret->params[1].name == "k" && secret->params[1].type == Type::I32,
              "Secret explicit scalar parameter");
    }
    check(secret->linkName() == "Meta.Color$Secret", "Secret link name");

    const int secretIndex = functionIndex(program, secret);
    const Expr* viaCall = via->body
                              ? findCallBySymbolInStmt(*via->body, secretIndex)
                              : nullptr;
    check(viaCall && viaCall->kind == Expr::Kind::Call && viaCall->args.size() == 2,
          "Via calls this.Secret(k) rewritten to Call with hidden receiver");
    if (viaCall && viaCall->args.size() == 2) {
        check(viaCall->args[0] && viaCall->args[0]->kind == Expr::Kind::Var &&
                  viaCall->args[0]->name == "this" && viaCall->args[0]->mode == Mode::In,
              "Via hidden receiver argument this In");
        check(viaCall->args[1] && viaCall->args[1]->kind == Expr::Kind::Var &&
                  viaCall->args[1]->name == "k",
              "Via explicit argument k");
    }

    check(pass->returnType.kind == Type::Kind::Enum && pass->returnType.enumId == colorId,
          "Pass returns Color");
    checkEq(takeIn->params.size(), 2, "TakeIn receiver plus in Color");
    if (takeIn->params.size() == 2) {
        check(takeIn->params[1].name == "other" && takeIn->params[1].mode == Mode::In &&
                  takeIn->params[1].type.kind == Type::Kind::Enum &&
                  takeIn->params[1].type.enumId == colorId,
              "TakeIn explicit in Color parameter");
    }
    check(swap->mutatesReceiver && swap->params.size() == 2 &&
              swap->params[0].mode == Mode::Ref && swap->params[1].mode == Mode::Ref &&
              swap->params[1].type.enumId == colorId,
          "Swap receiver and explicit ref enum parameter");

    const EnumDef* nestedOption = concreteEnum(program, "Option", {"Option<i32>"});
    check(nested != nullptr && nestedOption != nullptr,
          "GtGt nested return type instantiates Option<Option<i32>>");
    if (nestedOption) {
        check(nested->returnType.enumId == nestedOption->id &&
                  nested->returnType.kind == Type::Kind::PayloadEnum &&
                  nestedOption->methods.empty(),
              "Nested return type concrete payload enum and clone methods cleared");
        check(nested->params[0].type.enumId == colorId &&
                  nested->params[0].type.kind == Type::Kind::Enum,
              "GtGt lookahead does not disturb receiver type");
    }
    check(nextResult->returnType.kind == Type::Kind::Enum &&
              nextResult->returnType.enumId == resultId,
          "Qualified return type resolves concrete enum");

    const Function* score = findMethod(program, "Result", "Score");
    const Function* clear = findMethod(program, "Result", "Clear");
    check(score && clear, "methods before and after enum variant parsed");
    if (score) {
        check(score->linkName() == "Meta.Result$Score" && score->returnType == Type::I32,
              "Result.Score method metadata");
    }
    if (clear) {
        check(clear->mutatesReceiver && clear->params.size() == 1 &&
                  clear->params[0].mode == Mode::Ref,
              "Result.Clear mut Ref receiver");
        const Expr* clearAssign = clear->body ? findThisAssignmentInStmt(*clear->body) : nullptr;
        check(clearAssign && clearAssign->b &&
                  clearAssign->b->kind == Expr::Kind::EnumValue &&
                  clearAssign->b->enumId == resultId && clearAssign->b->variant == 0,
              "Result.Clear assigns whole receiver variant");
    }

    const Function* weirdA = findMethod(program, "Weird", "A");
    const Function* weirdB = findMethod(program, "Weird", "B");
    const Function* weirdC = findMethod(program, "Weird", "C");
    check(weirdA && weirdB && weirdC, "methods between/trailing variants parsed");
    if (weirdB) {
        const Expr* ret = returnExpr(*weirdB);
        check(ret && ret->kind == Expr::Kind::IntLit && ret->intValue == 2,
              "Weird.B block body return value");
    }
    check(findFree(program, "Code") == nullptr && findFree(program, "Set") == nullptr,
          "enum methods never enter free function lookup");
    const Function* mainFn = findFree(program, "Main");
    check(mainFn != nullptr, "free Main preserved alongside enum methods");
    if (mainFn) {
        const std::vector<const Expr*> exprs = exprStatements(*mainFn);
        check(exprs.size() >= 2, "Main calls rewritten to expressions");
        const int setIndex = functionIndex(program, set);
        const int clearIndex = functionIndex(program, clear);
        const int codeIndex = functionIndex(program, code);
        check(findCallBySymbolInStmt(*mainFn->body, setIndex) != nullptr,
              "Main Set call resolves enum method symbol");
        check(findCallBySymbolInStmt(*mainFn->body, clearIndex) != nullptr,
              "Main Clear call resolves enum method symbol");
        const Expr* mainCodeCall = findCallBySymbolInStmt(*mainFn->body, codeIndex);
        check(mainCodeCall && mainCodeCall->args.size() == 1 && mainCodeCall->args[0] &&
                  mainCodeCall->args[0]->kind == Expr::Kind::Var &&
                  mainCodeCall->args[0]->name == "c" &&
                  mainCodeCall->args[0]->mode == Mode::In,
              "Main c.Code() call resolves with In receiver");
    }
}

void testLookupRewriteAndImplicitFields() {
    const std::string source = R"(
namespace Use;
using std;

public struct Point {
    public i32 X;
    public i32 Get() => X;
    public mut void SetX(i32 v) { X = v; }
}
public enum Color {
    Red, Green, Blue,
    public i32 Code() => match (this) { Color.Red => 0, Color.Green => 1, else => 2, };
    public mut void Set(Color c) { this = c; }
    public Color Pass() => this;
}
public enum Result {
    Ok(i32, str), Err(i32), None,
    public i32 Score() => match (this) {
        Result.Ok(n, s) => n + Str.Length(s),
        Result.Err(e) => e,
        Result.None => -1,
    };
    public mut void Clear() { this = Result.None; }
}
public struct Holder {
    public Color Mode;
    public Result R;
    public i32 Total() => Mode.Code() + R.Score();
    public i32 Explicit() => this.Mode.Code();
    public Color ModePass() => Mode.Pass();
    public mut void Paint(Color c) { Mode.Set(c); }
}
private i32 UseMethods(Color c, Result r) {
    mut Color local = c;
    local.Set(Color.Green);
    mut Result mr = r;
    mr.Clear();
    return local.Code() + mr.Score();
}
public i32 Main() {
    mut Color c = Color.Red;
    c.Set(Color.Blue);
    i32 a = c.Code();
    mut Result r = Result.Ok(2, "xy");
    i32 b = r.Score();
    r.Clear();
    mut Holder h = Holder(Color.Green, Result.None);
    i32 t = h.Total();
    h.Paint(Color.Red);
    Color p = h.ModePass();
    return a + b + t + p.Code() + UseMethods(c, r);
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "enum method lookup/implicit field source analyzes cleanly");
    if (diags.hasErrors()) {
        printErrors(diags);
        return;
    }
    const int pointId = structIndex(program, "Point");
    const int colorId = enumIndex(program, "Color");
    const int resultId = enumIndex(program, "Result");
    const int holderId = structIndex(program, "Holder");
    check(pointId == 0 && colorId == 0, "struct id 0 and enum id 0 coexist");
    check(resultId == 1 && holderId == 1, "struct/enum numeric ids overlap independently");
    const Function* colorCode = findMethod(program, "Color", "Code");
    const Function* colorSet = findMethod(program, "Color", "Set");
    const Function* resultScore = findMethod(program, "Result", "Score");
    const Function* pointGet = findMethod(program, "Point", "Get");
    const Function* total = findMethod(program, "Holder", "Total");
    const Function* explicitCall = findMethod(program, "Holder", "Explicit");
    const Function* modePass = findMethod(program, "Holder", "ModePass");
    const Function* paint = findMethod(program, "Holder", "Paint");
    const Function* mainFn = findFree(program, "Main");
    check(colorCode && colorSet && resultScore && pointGet && total && explicitCall &&
              modePass && paint && mainFn,
          "all scalar/payload/struct methods present");
    if (!(colorCode && colorSet && resultScore && pointGet && total && explicitCall &&
          modePass && paint && mainFn)) {
        return;
    }
    checkEq(colorCode->ownerId, 0, "Color method ownerId enum id 0");
    checkEq(pointGet->ownerId, 0, "Point method ownerId struct id 0");
    check(colorCode->ownerIsEnum && !pointGet->ownerIsEnum,
          "owner kind distinguishes overlapping ids");

    const int codeIdx = functionIndex(program, colorCode);
    const int scoreIdx = functionIndex(program, resultScore);
    const int passIdx = functionIndex(program, findMethod(program, "Color", "Pass"));
    const Expr* totalCall = total->body ? findCallBySymbolInStmt(*total->body, codeIdx) : nullptr;
    check(totalCall && totalCall->args.size() == 1 && totalCall->args[0],
          "implicit Mode.Code() resolved to enum method Call");
    if (totalCall && totalCall->args.size() == 1 && totalCall->args[0]) {
        const Expr* recv = totalCall->args[0].get();
        check(recv->kind == Expr::Kind::Member && recv->name == "Mode" &&
                  recv->field == 0 && recv->a &&
                  recv->a->kind == Expr::Kind::Var && recv->a->name == "this",
              "implicit field receiver rewritten to this.Mode");
        check(recv->type.isEnum() && recv->type.enumId == colorId,
              "implicit field receiver typed Color");
        check(recv->mode == Mode::In, "read-only implicit field receiver In");
    }
    const Expr* totalScore = total->body ? findCallBySymbolInStmt(*total->body, scoreIdx) : nullptr;
    check(totalScore && totalScore->args.size() == 1 && totalScore->args[0] &&
              totalScore->args[0]->kind == Expr::Kind::Member &&
              totalScore->args[0]->name == "R" && totalScore->args[0]->field == 1 &&
              totalScore->args[0]->mode == Mode::In,
          "implicit payload enum field R.Score() rewritten with hidden receiver");
    const Expr* explicitCode = explicitCall->body
                                   ? findCallBySymbolInStmt(*explicitCall->body, codeIdx)
                                   : nullptr;
    check(explicitCode && explicitCode->args.size() == 1 && explicitCode->args[0] &&
              explicitCode->args[0]->kind == Expr::Kind::Member &&
              explicitCode->args[0]->name == "Mode" &&
              explicitCode->args[0]->a &&
              explicitCode->args[0]->a->kind == Expr::Kind::Var &&
              explicitCode->args[0]->a->name == "this",
          "explicit this.Mode.Code() receiver remains this.Mode");
    const Expr* modePassCall = modePass->body
                                   ? findCallBySymbolInStmt(*modePass->body, passIdx)
                                   : nullptr;
    check(modePassCall && modePassCall->args.size() == 1 && modePassCall->args[0] &&
              modePassCall->args[0]->kind == Expr::Kind::Member &&
              modePassCall->args[0]->name == "Mode",
          "implicit Mode.Pass() rewritten to Member receiver");

    const Expr* paintSet = paint->body
                               ? findCallBySymbolInStmt(*paint->body, functionIndex(program, colorSet))
                               : nullptr;
    check(paintSet && paintSet->args.size() == 2, "Paint calls Mode.Set(c) with two args");
    if (paintSet && paintSet->args.size() == 2) {
        check(paintSet->args[0] && paintSet->args[0]->kind == Expr::Kind::Member &&
                  paintSet->args[0]->name == "Mode" && paintSet->args[0]->mode == Mode::Ref,
              "mut implicit field receiver Mode is Member Ref");
        check(paintSet->args[1] && paintSet->args[1]->kind == Expr::Kind::Var &&
                  paintSet->args[1]->name == "c",
              "Paint explicit enum arg c");
    }

    const std::vector<const Expr*> mainExprs = exprStatements(*mainFn);
    bool sawSetCall = false;
    for (const Expr* expr : mainExprs) {
        if (!expr) continue;
        if (expr->kind == Expr::Kind::Call && expr->symbol == functionIndex(program, colorSet) &&
            expr->args.size() == 2 && expr->args[0] &&
            expr->args[0]->kind == Expr::Kind::Var && expr->args[0]->name == "c" &&
            expr->args[0]->mode == Mode::Ref) {
            sawSetCall = true;
        }
    }
    check(sawSetCall, "Main c.Set(Color.Blue) rewritten Call with Ref receiver");
    const Expr* mainCodeCall = findCallBySymbolInStmt(*mainFn->body, codeIdx);
    check(mainCodeCall && mainCodeCall->args.size() == 1 && mainCodeCall->args[0] &&
              mainCodeCall->args[0]->kind == Expr::Kind::Var &&
              mainCodeCall->args[0]->name == "c" && mainCodeCall->args[0]->mode == Mode::In,
          "Main c.Code() rewritten Call with In receiver");

    const Function* use = findFree(program, "UseMethods");
    check(use != nullptr, "UseMethods present");
    if (use) {
        const int setIdx = functionIndex(program, colorSet);
        const int clearIdx = functionIndex(program, findMethod(program, "Result", "Clear"));
        check(findCallBySymbolInStmt(*use->body, setIdx) != nullptr &&
                  findCallBySymbolInStmt(*use->body, clearIdx) != nullptr,
              "calls inside helper function resolve enum methods");
    }

    expectCode("enum method has no implicit struct field",
               "namespace Bad; public struct Point { public i32 X; } "
               "public enum Color { Red, public i32 Code() => X; } public i32 Main() => 0;",
               "E0321");
    expectCode("enum method has no bare variant",
               "namespace Bad; public enum Color { Red, public i32 Code() => Red; } "
               "public i32 Main() => 0;",
               "E0321");
    expectClean("read-only rvalue struct method call",
                "namespace Good; public enum Color { Red, public i32 Code() => 0; } "
                "public struct Holder { public Color Mode; public i32 Get() => Mode.Code(); } "
                "public i32 Main() => Holder(Color.Red).Get();");
    expectCode("mut rvalue struct method call still E0406",
               "namespace Bad; public struct S { public i32 X; public mut void Set(i32 v) { X = v; } } "
               "public i32 Main() { S(1).Set(2); return 0; }", "E0406");
    expectClean("struct method implicit enum field call resolves",
                "namespace Good; using std; public enum Color { Red, "
                "public i32 Code() => 0; } "
                "public struct Holder { public Color Mode; public i32 Get() => Mode.Code(); } "
                "public i32 Main() { Holder h = Holder(Color.Red); return h.Get(); }");
}

void testPayloadMethodMatchBindingsAndGuards() {
    const std::string source = R"(
namespace PM;
using std;
public enum Result {
    Ok(i32, str), Err(i32), None,
    public i32 Score() => match (this) {
        Result.Ok(n, s) if n > 10 => n + Str.Length(s) + 10,
        Result.Ok(n, s) => n + Str.Length(s),
        Result.Err(e) => e,
        Result.None => -1,
    };
    public i32 Statement() {
        match (this) {
            Result.Ok(n, s) => {
                mut i32 t = n;
                t = t + Str.Length(s);
                return t;
            }
            Result.Err(e) => { return e; }
            Result.None => { return 0; }
        }
        return -1;
    }
    public bool IsOk() => match (this) { Result.Ok(v, s) => true, else => false, };
    public mut void Clear() { this = Result.None; }
    public mut void Reset(i32 n, str s) { this = Result.Ok(n, s); }
    public mut void Bump() {
        this = match (this) {
            Result.Ok(n, s) => Result.Ok(n + 1, s),
            Result.Err(e) => Result.Err(e + 1),
            Result.None => Result.None,
        };
    }
}
public i32 Main() {
    mut Result r = Result.Ok(4, "ab");
    i32 a = r.Score();
    r.Bump();
    r.Clear();
    r.Reset(2, "x");
    return a + r.Score();
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "payload enum method match source analyzes cleanly");
    if (diags.hasErrors()) {
        printErrors(diags);
        return;
    }
    const int resultId = enumIndex(program, "Result");
    const Function* score = findMethod(program, "Result", "Score");
    const Function* statement = findMethod(program, "Result", "Statement");
    const Function* isOk = findMethod(program, "Result", "IsOk");
    const Function* clear = findMethod(program, "Result", "Clear");
    const Function* reset = findMethod(program, "Result", "Reset");
    const Function* bump = findMethod(program, "Result", "Bump");
    check(score && statement && isOk && clear && reset && bump,
          "payload enum methods present");
    if (!(score && statement && isOk && clear && reset && bump)) return;

    check(score->params.size() == 1 && score->params[0].mode == Mode::In &&
              score->params[0].type.kind == Type::Kind::PayloadEnum &&
              score->params[0].type.enumId == resultId,
          "payload read-only hidden receiver typed payload enum");
    const Expr* scoreMatch = returnedMatchInFunction(score);
    check(scoreMatch && scoreMatch->matchArms.size() == 4 && scoreMatch->exhaustive,
          "Score match(this) expression shape");
    if (scoreMatch && scoreMatch->matchArms.size() == 4) {
        check(scoreMatch->matchArms[0].guard != nullptr, "Score guarded first arm");
        const MatchExprArm& okArm = scoreMatch->matchArms[0];
        check(okArm.patterns.size() == 1 && okArm.patterns[0].enumId == resultId &&
                  okArm.patterns[0].variant == 0 &&
                  okArm.patterns[0].bindings.size() == 2,
              "Score Ok binding pattern metadata");
        if (okArm.patterns[0].bindings.size() == 2) {
            check(okArm.patterns[0].bindings[0].name == "n" &&
                      okArm.patterns[0].bindings[0].type == Type::I32,
                  "Score Ok n binding i32");
            check(okArm.patterns[0].bindings[1].name == "s" &&
                      okArm.patterns[0].bindings[1].type == Type::Str,
                  "Score Ok s binding str");
        }
        check(scoreMatch->matchArms[1].guard == nullptr, "Score fallback Ok arm unguarded");
        check(scoreMatch->matchArms[3].patterns.size() == 1 &&
                  scoreMatch->matchArms[3].patterns[0].variant == 2,
              "Score None arm pattern variant 2");
    }

    const Stmt* stmtMatch = statement->body ? findStmt(*statement, Stmt::Kind::Match) : nullptr;
    check(stmtMatch && stmtMatch->kind == Stmt::Kind::Match && stmtMatch->exhaustive &&
              stmtMatch->arms.size() == 3,
          "Statement match(this) statement shape");
    if (stmtMatch) {
        check(stmtMatch->expr && stmtMatch->expr->kind == Expr::Kind::Var &&
                  stmtMatch->expr->name == "this",
              "Statement match scrutinee this");
        check(stmtMatch->arms[0].body &&
                  stmtMatch->arms[0].body->kind == Stmt::Kind::Block &&
                  stmtMatch->arms[0].body->stmts.size() == 3,
              "Statement Ok arm block declares and returns");
    }

    const Expr* isOkMatch = returnedMatchInFunction(isOk);
    check(isOkMatch && isOkMatch->matchArms.size() == 2 &&
              isOkMatch->matchArms[1].isElse && isOkMatch->exhaustive,
          "IsOk match expression with else");
    const Expr* bumpAssign = bump->body ? findThisAssignmentInStmt(*bump->body) : nullptr;
    check(bumpAssign && bumpAssign->b && bumpAssign->b->kind == Expr::Kind::Match &&
              bumpAssign->b->matchArms.size() == 3,
          "Bump assigns whole receiver from match expression");

    expectCode("payload method readonly this field E0412",
               "namespace Bad; public enum Result { Ok(i32, str), None, "
               "public i32 Bad() => this.Ok; } public i32 Main() => 0;", "E0412");
    expectCode("payload method this.X E0412",
               "namespace Bad; public enum Result { Ok(i32, str), None, "
               "public i32 Bad() => this.X; } public i32 Main() => 0;", "E0412");
    expectCode("payload method non-call method E0412",
               "namespace Bad; public enum Result { Ok(i32, str), None, "
               "public i32 Score() => 0; } public i32 Main() { Result r = Result.None; "
               "return r.Score; }", "E0412");
    expectCode("payload method readonly receiver assignment E0407",
               "namespace Bad; public enum Result { Ok(i32, str), None, "
               "public i32 Bad() { this = Result.None; return 0; } } "
               "public i32 Main() => 0;", "E0407");
    expectCode("payload method mut on immutable local E0405",
               "namespace Bad; public enum Result { Ok(i32, str), None, "
               "public mut void Clear() { this = Result.None; } } "
               "public i32 Main() { Result r = Result.None; r.Clear(); return 0; }", "E0405");
    expectCode("payload method binding assignment E0320",
               "namespace Bad; public enum Result { Ok(i32, str), None, "
               "public i32 Bad() { match (this) { Result.Ok(x, s) => { x = 2; } "
               "Result.None => { } } return 0; } } public i32 Main() => 0;", "E0320");
    expectCode("payload method binding ref E0362",
               "namespace Bad; private void Bump(ref i32 v) { v = v + 1; } "
               "public enum Result { Ok(i32, str), None, "
               "public i32 Bad() { match (this) { Result.Ok(x, s) => { Bump(ref x); } "
               "Result.None => { } } return 0; } } public i32 Main() => 0;", "E0362");
    expectClean("payload method guarded binding reads allowed",
                "namespace Good; using std; public enum Result { Ok(i32, str), None, "
                "public i32 Score() => match (this) { "
                "Result.Ok(n, s) if n > 0 && Str.Length(s) > 0 => n + Str.Length(s), "
                "Result.Ok(n, s) => n, Result.None => -1, }; } "
                "public i32 Main() { Result r = Result.Ok(1, \"a\"); return r.Score(); }");
}

void testDiagnostics() {
    expectCode("this outside method remains E0401",
               "namespace Bad; public i32 Main() { return this; }", "E0401");
    expectCode("duplicate enum method E0402",
               "namespace Bad; public enum Color { Red, public i32 Code() => 0; "
               "private i32 Code() => 1; } public i32 Main() => 0;", "E0402");
    expectCode("enum method variant collision E0402",
               "namespace Bad; public enum Color { Red, public i32 Red() => 0; Green } "
               "public i32 Main() => 0;", "E0402");
    expectCode("duplicate generic enum method E0402",
               "namespace Bad; public enum Option<T> { None, Some(T), "
               "public T UnwrapOr(T f) => f; private T UnwrapOr(T f) => f; } "
               "public i32 Main() => 0;", "E0402");
    expectCode("generic enum method variant collision E0402",
               "namespace Bad; public enum Option<T> { None, Some(T), "
               "public i32 None() => 0; } public i32 Main() => 0;", "E0402");
    expectCode("unknown scalar enum method E0403",
               "namespace Bad; public enum Color { Red, public i32 Code() => 0; } "
               "public i32 Main() { Color c = Color.Red; return c.Missing(); }", "E0403");
    expectCode("unknown payload enum method E0403",
               "namespace Bad; public enum Result { Ok(i32), None, public i32 Code() => 0; } "
               "public i32 Main() { Result r = Result.Ok(1); return r.Missing(); }", "E0403");
    expectCode("unknown generic enum method E0403",
               "namespace Bad; public enum Option<T> { None, Some(T), "
               "public T UnwrapOr(T f) => f; } public i32 Main() { Option<i32> o = Option::<i32>.None; "
               "return o.Missing(); }", "E0403");
    expectCode("unknown method on non-enum receiver remains E0403",
               "namespace Bad; public i32 Main() { i32 x = 1; return x.Missing(); }", "E0403");

    expectFileCode("private scalar enum method cross namespace E0404",
                   {"namespace Lib; public enum Color { Red, private i32 Secret() => 0; }",
                    "namespace App; using Lib; public i32 Main() { Color c = Color.Red; return c.Secret(); }"},
                   "E0404");
    expectFileCode("private payload enum method cross namespace E0404",
                   {"namespace Lib; public enum Result { Ok(i32), None, private i32 Hidden() => 0; }",
                    "namespace App; using Lib; public i32 Main() { Result r = Result.None; return r.Hidden(); }"},
                   "E0404");
    expectFileCode("private generic enum method cross namespace E0404",
                   {"namespace Lib; public enum Option<T> { None, Some(T), private T Hidden(T f) => f; }",
                    "namespace App; using Lib; public i32 Main() { Option<i32> o = Option::<i32>.None; return o.Hidden(0); }"},
                   "E0404");
    expectFileClean("private enum method same namespace across files",
                    {"namespace Lib; public enum Color { Red, private i32 Secret() => 1; "
                     "public i32 Expose() => this.Secret(); }",
                     "namespace Lib; public i32 Peer(Color c) => c.Secret();",
                     "namespace App; using Lib; public i32 Main() { Color c = Color.Red; return Peer(c); }"});
    expectFileClean("private generic enum method same namespace across files",
                    {"namespace Lib; public enum Option<T> { None, Some(T), "
                     "private T Hidden(T f) => f; public T Expose(T f) => this.Hidden(f); }",
                     "namespace Lib; public i32 Peer(Option<i32> o) => o.Hidden(0);",
                     "namespace App; using Lib; public i32 Main() { Option<i32> o = Option::<i32>.None; "
                     "return o.Expose(1) + Peer(o); }"});
    expectClean("private enum method callable in same namespace",
                "namespace Good; public enum Color { Red, private i32 Secret() => 1; "
                "public i32 Expose() => this.Secret(); } "
                "private i32 Peer(Color c) => c.Secret(); "
                "public i32 Main() { Color c = Color.Red; return c.Expose() + Peer(c); }");

    expectCode("mut enum method immutable local E0405",
               "namespace Bad; public enum Color { Red, Blue, "
               "public mut void Set(Color c) { this = c; } } "
               "public i32 Main() { Color c = Color.Red; c.Set(Color.Blue); return 0; }", "E0405");
    expectCode("mut enum method in parameter E0405",
               "namespace Bad; public enum Color { Red, Blue, "
               "public mut void Set(Color c) { this = c; } } "
               "private i32 Read(in Color c) { c.Set(Color.Blue); return 0; } "
               "public i32 Main() { Color c = Color.Red; return Read(in c); }", "E0405");
    expectCode("mut enum method readonly this E0405",
               "namespace Bad; public enum Color { Red, Blue, "
               "public mut void Set(Color c) { this = c; } "
               "public void Bad() { this.Set(Color.Blue); } } "
               "public i32 Main() => 0;", "E0405");
    expectCode("mut enum method immutable binding E0405",
               "namespace Bad; public enum Inner { A, public mut void Set(Inner x) { this = x; } } "
               "public enum Wrap { W(Inner), N } public i32 Main() { Wrap w = Wrap.W(Inner.A); "
               "match (w) { Wrap.W(v) => { v.Set(Inner.A); } Wrap.N => { } } return 0; }",
               "E0405");
    expectCode("mut enum method immutable nested field root E0405",
               "namespace Bad; public enum Color { Red, Blue, "
               "public mut void Set(Color c) { this = c; } } "
               "public struct Holder { public Color Mode; } "
               "public i32 Main() { Holder h = Holder(Color.Red); h.Mode.Set(Color.Blue); return 0; }",
               "E0405");
    expectCode("mut generic enum method immutable local E0405",
               "namespace Bad; public enum Option<T> { None, Some(T), "
               "public mut void Clear() { this = Option::<T>.None; } } "
               "public i32 Main() { Option<i32> o = Option::<i32>.None; o.Clear(); return 0; }",
               "E0405");
    expectClean("mut enum method on mutable local and nested field",
                "namespace Good; public enum Color { Red, Blue, "
                "public mut void Set(Color c) { this = c; } } "
                "public struct Holder { public Color Mode; } "
                "public i32 Main() { mut Color c = Color.Red; c.Set(Color.Blue); "
                "mut Holder h = Holder(Color.Red); h.Mode.Set(Color.Blue); "
                "Color copy = Color.Red; return copy == Color.Red ? 0 : 1; }");
    expectClean("read-only enum method on immutable receiver",
                "namespace Good; public enum Color { Red, public i32 Code() => 0; } "
                "public i32 Main() { Color c = Color.Red; return c.Code(); }");

    expectClean("enum method rvalue constant",
                "namespace Good; public enum Color { Red, public i32 Code() => 0; } "
                "public i32 Main() { return Color.Red.Code(); }");
    expectClean("enum method rvalue constructor",
                "namespace Good; public enum Result { Ok(i32), None, public i32 Code() => 0; } "
                "public i32 Main() { return Result.Ok(1).Code(); }");
    expectClean("enum method rvalue call",
                "namespace Good; public enum Color { Red, public i32 Code() => 0; } "
                "private Color Make() => Color.Red; public i32 Main() { return Make().Code(); }");
    expectCode("mut enum method rvalue constant E0406",
               "namespace Bad; public enum Color { Red, Blue, public mut void Set(Color c) { this = c; } } "
               "public i32 Main() { Color.Red.Set(Color.Blue); return 0; }", "E0406");
    expectCode("enum method type-qualified scalar E0406",
               "namespace Bad; public enum Color { Red, public i32 Code() => 0; } "
               "public i32 Main() => Color.Code();", "E0406");
    expectCode("enum method type-qualified payload E0406",
               "namespace Bad; public enum Result { Ok(i32), None, public i32 Code() => 0; } "
               "public i32 Main() => Result.Code();", "E0406");
    expectCode("generic enum method type-qualified E0406",
               "namespace Bad; public enum Option<T> { None, Some(T), "
               "public T UnwrapOr(T f) => f; } public i32 Main() => Option::<i32>.UnwrapOr(0);",
               "E0406");
    expectCode("generic enum method fully-qualified type receiver E0406",
               "namespace Bad; public enum Option<T> { None, Some(T), "
               "public T UnwrapOr(T f) => f; } public i32 Main() => Bad.Option::<i32>.UnwrapOr(0);",
               "E0406");
    expectCode("type-qualified unknown member remains E0412",
               "namespace Bad; public enum Color { Red, public i32 Code() => 0; } "
               "public i32 Main() => Color.Missing();", "E0412");
    expectCode("type-qualified unknown generic member remains E0412",
               "namespace Bad; public enum Option<T> { None, Some(T), "
               "public T UnwrapOr(T f) => f; } public i32 Main() => Option::<i32>.Missing();",
               "E0412");
    expectCode("read-only enum method this assignment E0407",
               "namespace Bad; public enum Color { Red, Blue, "
               "public i32 Bad() { this = Color.Blue; return 0; } } "
               "public i32 Main() => 0;", "E0407");
    expectCode("read-only payload enum method this assignment E0407",
               "namespace Bad; public enum Result { Ok(i32), None, "
               "public i32 Bad() { this = Result.None; return 0; } } "
               "public i32 Main() => 0;", "E0407");
    expectCode("read-only generic enum method this assignment E0407",
               "namespace Bad; public enum Option<T> { None, Some(T), "
               "public i32 Bad() { this = Option::<T>.None; return 0; } } "
               "public i32 Main() { Option<i32> o = Option::<i32>.None; return o.Bad(); }",
               "E0407");

    expectCode("enum method export modifier E0408",
               "namespace Bad; public enum Color { Red, export i32 Get() => 0; } "
               "public i32 Main() => 0;", "E0408");
    expectCode("enum method extern modifier E0408",
               "namespace Bad; public enum Color { Red, "
               "extern(\"libc.so.6\", \"msvcrt.dll\") i32 Get() => 0; } "
               "public i32 Main() => 0;", "E0408");
    expectCode("enum method static modifier E0408",
               "namespace Bad; public enum Color { Red, static i32 Get() => 0; } "
               "public i32 Main() => 0;", "E0408");
    expectCode("enum method unsafe modifier E0408",
               "namespace Bad; public enum Color { Red, unsafe i32 Get() => 0; } "
               "public i32 Main() => 0;", "E0408");
    expectCode("enum method duplicate mut E0408",
               "namespace Bad; public enum Color { Red, public mut mut i32 Get() => 0; } "
               "public i32 Main() => 0;", "E0408");
    expectCode("enum field-shaped member E0408",
               "namespace Bad; public enum Color { Red, public i32 X; } "
               "public i32 Main() => 0;", "E0408");
    expectCode("payload enum field-shaped member E0408",
               "namespace Bad; public enum Result { Ok(i32), public str Name; } "
               "public i32 Main() => 0;", "E0408");
    expectCode("enum mut variant E0408",
               "namespace Bad; public enum Color { mut Red, Green } "
               "public i32 Main() => 0;", "E0408");
    expectCode("enum public visibility on variant E0408",
               "namespace Bad; public enum Color { public Red, Green } "
               "public i32 Main() => 0;", "E0408");
    expectCode("enum private visibility on variant E0408",
               "namespace Bad; public enum Color { private Red, Green } "
               "public i32 Main() => 0;", "E0408");
    expectCode("payload enum public visibility on variant E0408",
               "namespace Bad; public enum Result { Ok(i32), public Err(str) } "
               "public i32 Main() => 0;", "E0408");
    expectCode("enum private visibility on discriminant variant E0408",
               "namespace Bad; public enum Color { Red = 1, private Green = 2 } "
               "public i32 Main() => 0;", "E0408");
    expectCode("enum public mut visibility on variant E0408",
               "namespace Bad; public enum Color { public mut Red, Green } "
               "public i32 Main() => 0;", "E0408");
    expectClean("enum declaration and method visibility combinations parse",
                "namespace Good; using std; "
                "private enum Hidden { Red, public i32 Code() => 0; } "
                "public enum Shown { Red = 1, Blue = 2, "
                "mut public void Set(Shown s) { this = s; } "
                "private mut i32 Reset() { this = Shown.Red; return 0; } "
                "private i32 Get() => 0; public i32 Read() => this.Get(); } "
                "public i32 Main() { mut Shown s = Shown.Red; s.Set(Shown.Blue); "
                "Hidden h = Hidden.Red; return s.Reset() + h.Code() + s.Read(); }");
    expectCode("empty enum with methods E0414",
               "namespace Bad; public enum Empty { public i32 Get() => 0; } "
               "public i32 Main() => 0;", "E0414");
    expectCode("enum value field access E0412",
               "namespace Bad; public enum Color { Red, public i32 Code() => 0; } "
               "public i32 Main() { Color c = Color.Red; return c.X; }", "E0412");
    expectCode("enum method non-call member E0412",
               "namespace Bad; public enum Color { Red, public i32 Code() => 0; } "
               "public i32 Main() { Color c = Color.Red; return c.Code; }", "E0412");
    expectCode("enum method this field access E0412",
               "namespace Bad; public enum Color { Red, public i32 Bad() => this.X; } "
               "public i32 Main() => 0;", "E0412");
    expectCode("enum method this non-call method E0412",
               "namespace Bad; public enum Color { Red, public i32 Code() => 0; "
               "public i32 Bad() => this.Code; } public i32 Main() => 0;", "E0412");
    expectCode("unknown enum variant path E0412",
               "namespace Bad; public enum Color { Red, public i32 Code() => 0; } "
               "public i32 Main() { Color c = Color.Missing; return 0; }", "E0412");
    expectCode("unknown enum variant call E0412",
               "namespace Bad; public enum Color { Red, public i32 Code() => 0; } "
               "public i32 Main() { Color c = Color.Missing(); return 0; }", "E0412");

    expectCode("enum method explicit type args E0502",
               "namespace Bad; public enum Color { Red, public i32 Code() => 0; } "
               "public i32 Main() { Color c = Color.Red; return c.Code::<i32>(); }", "E0502");
    expectCode("generic enum method explicit type args E0502",
               "namespace Bad; public enum Option<T> { None, Some(T), "
               "public T UnwrapOr(T f) => f; } public i32 Main() { Option<i32> o = Option::<i32>.None; "
               "return o.UnwrapOr::<i32>(0); }", "E0502");
    expectClean("concrete enum method own type parameter",
                "namespace Good; public enum Color { Red, public T Id<T>(T x) => x; } "
                "public i32 Main() { Color c = Color.Red; return c.Id(1); }");
    expectClean("generic enum method own type parameter",
                "namespace Good; public enum Option<T> { None, Some(T), "
                "public U Id<U>(U x) => x; } public i32 Main() { Option<i32> o = Option::<i32>.None; "
                "return o.Id(1); }");
    {
        Diagnostics ownDiags;
        analyze("namespace Good; public enum Color { Red, public T Id<T>(T x) => x; } "
                "public i32 Main() { Color c = Color.Red; return c.Id(1); }", ownDiags);
        check(!ownDiags.hasErrors(), "concrete own-type-param call analyzes cleanly");
        check(!hasCode(ownDiags, "E0403"),
              "concrete own-type-param call has no E0403 cascade");
    }
    {
        Diagnostics ownDiags;
        analyze("namespace Good; public enum Option<T> { None, Some(T), "
                "public U Id<U>(U x) => x; } public i32 Main() { Option<i32> o = Option::<i32>.None; "
                "return o.Id(1); }", ownDiags);
        check(!ownDiags.hasErrors(), "generic own-type-param call analyzes cleanly");
        check(!hasCode(ownDiags, "E0403"),
              "generic own-type-param call has no E0403 cascade");
    }
    expectCode("growing generic enum method recursion E0506",
               "namespace Bad; public struct Box<T> { public T V; } "
               "public enum Option<T> { None, Some(T), public i32 Loop() { "
               "Option<Box<T>> b = Option::<Box<T>>.None; return b.Loop(); } } "
               "public i32 Main() { Option<i32> o = Option::<i32>.None; return o.Loop(); }",
               "E0506");
    expectCode("cached generic enum method recursion E0506",
               "namespace Bad; public enum Option<T> { None, Some(T), "
               "public i32 Recurse() { Option<i32> fixed = Option::<i32>.None; return fixed.Recurse(); } } "
               "public i32 Main() { Option<i32> a = Option::<i32>.None; Option<i64> b = Option::<i64>.None; "
               "return a.Recurse() + b.Recurse(); }", "E0506");

    expectCode("enum method arity excludes hidden receiver E0331",
               "namespace Bad; public enum Color { Red, public i32 Add(i32 d) => d; } "
               "public i32 Main() { Color c = Color.Red; return c.Add(1, 2); }", "E0331");
    expectCode("enum method argument mode mismatch E0360",
               "namespace Bad; public enum Color { Red, Blue, "
               "public i32 AddIn(in Color o) => 0; } public i32 Main() { "
               "mut Color p = Color.Red; mut Color q = Color.Blue; return p.AddIn(ref q); }",
               "E0360");
    expectCode("enum method argument type mismatch E0310",
               "namespace Bad; public enum Color { Red, public i32 Add(i32 d) => d; } "
               "public i32 Main() { Color c = Color.Red; return c.Add(\"bad\"); }", "E0310");
    expectCode("enum method body return mismatch E0310",
               "namespace Bad; public enum Color { Red, public i32 Bad() => \"x\"; } "
               "public i32 Main() => 0;", "E0310");
    expectCode("enum method borrow conflict mut receiver ref arg E0363",
               "namespace Bad; public enum Color { Red, "
               "public mut void Combine(ref Color o) { } } "
               "public i32 Main() { mut Color p = Color.Red; p.Combine(ref p); return 0; }",
               "E0363");
    expectCode("enum method borrow conflict read-only receiver ref arg E0363",
               "namespace Bad; public enum Color { Red, "
               "public i32 Mix(ref Color o) => 0; } "
               "public i32 Main() { mut Color p = Color.Red; return p.Mix(ref p); }",
               "E0363");
    expectCode("enum method borrow conflict mut receiver in arg E0363",
               "namespace Bad; public enum Color { Red, "
               "public mut void Mix(in Color o) { } } "
               "public i32 Main() { mut Color p = Color.Red; p.Mix(in p); return 0; }",
               "E0363");
    expectCode("enum method borrow conflict generic E0363",
               "namespace Bad; public enum Option<T> { None, Some(T), "
               "public mut void Combine(ref Option<T> o) { } } "
               "public i32 Main() { mut Option<i32> p = Option::<i32>.None; p.Combine(ref p); return 0; }",
               "E0363");
    expectCode("enum method explicit ref requires variable E0361",
               "namespace Bad; public enum Color { Red, public i32 Mix(ref Color o) => 0; } "
               "public i32 Main() { mut Color p = Color.Red; return p.Mix(ref Color.Red); }",
               "E0361");
}

void testGenericSubstitutionCacheAndPerInstance() {
    const std::string source = R"(
namespace GS;
using std;
public struct Box<T> {
    public T V;
    public T Get() => V;
}
public enum Option<T> {
    None, Some(T),
    public T UnwrapOr(T fallback) => match (this) {
        Option.None => fallback,
        Option.Some(v) => v,
    };
    public i32 Score(i32 bonus) => match (this) {
        Option.Some(v) if v > bonus => 100,
        Option.Some(v) => v,
        Option.None => -1,
    };
    public Option<T> OrElse(Option<T> other) => match (this) {
        Option.None => other,
        Option.Some(v) => this,
    };
    public Option<Box<T>> WrapBox() => match (this) {
        Option.None => Option::<Box<T>>.None,
        Option.Some(v) => Option::<Box<T>>.Some(Box::<T>(v)),
    };
    public mut void Clear() { this = Option::<T>.None; }
    public T Twice(T fallback) => this.UnwrapOr(fallback);
    public i32 Fact(i32 n) => n <= 1 ? 1 : n * this.Fact(n - 1);
    public i32 MutualA(i32 n) => n <= 0 ? 0 : 1 + this.MutualB(n - 1);
    public i32 MutualB(i32 n) => n <= 0 ? 10 : 2 + this.MutualA(n - 1);
    public Option<T> Unused() => this;
}
public enum Result<T, E> {
    Ok(T), Err(E),
    public T OrElse(T fallback) => match (this) {
        Result.Ok(v) => v,
        Result.Err(e) => fallback,
    };
    public Result<T, E> Keep() => this;
}
public enum Unit<T> {
    A, B,
    public bool IsA() => this == Unit::<T>.A;
    public mut void Flip() { this = this == Unit::<T>.A ? Unit::<T>.B : Unit::<T>.A; }
}
public struct Holder<T> {
    public Option<T> O;
    public T Or(T fallback) => O.UnwrapOr(fallback);
}
private i64 Dead(i64 x) {
    Option<i64> o = Option::<i64>.Some(x);
    return o.UnwrapOr(0);
}
public i32 Main() {
    mut Option<i32> a = Option::<i32>.Some(3);
    i32 b = a.Twice(0);
    Result<i32, str> r = Result::<i32, str>.Ok(b);
    Option<str> s = Option::<str>.Some("xy");
    Option<str> none = Option::<str>.None;
    Option<str> alt = none.OrElse(s);
    Option<i32> noneI = Option::<i32>.None;
    Option<i32> altI = noneI.OrElse(a);
    str twice = s.Twice("z");
    i32 p = a.Score(1);
    Option<Box<i32>> wrapped = a.WrapBox();
    Box<i32> boxed = wrapped.UnwrapOr(Box::<i32>(0));
    a.Clear();
    i32 fact = a.Fact(5);
    i32 mutual = a.MutualA(3);
    mut Unit<i32> u = Unit::<i32>.A;
    bool flag = u.IsA();
    u.Flip();
    Holder<i32> h = Holder::<i32>(Option::<i32>.Some(4));
    i32 held = h.Or(0);
    i32 kept = r.OrElse(0);
    Result<i32, str> rk = r.Keep();
    i32 keepVal = match (rk) { Result.Ok(v) => v, Result.Err(e) => 0, };
    return p + fact + mutual + (flag ? 1 : 0) + held + kept + boxed.Get() + keepVal +
           (alt.UnwrapOr("x") == "xy" ? 1 : 0) + (twice == "xy" ? 1 : 0) +
           (altI.UnwrapOr(0) == 3 ? 1 : 0);
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "generic enum method substitution source analyzes cleanly");
    if (diags.hasErrors()) {
        printErrors(diags);
        return;
    }
    auto indexOf = [&](const Function* target) -> int {
        return functionIndex(program, target);
    };
    const EnumDef* optTmpl = templateEnum(program, "Option");
    const int optTmplIdx = templateEnumIndex(program, "Option");
    const EnumDef* optI = concreteEnum(program, "Option", {"i32"});
    const EnumDef* optS = concreteEnum(program, "Option", {"str"});
    const EnumDef* optI64 = concreteEnum(program, "Option", {"i64"});
    const EnumDef* optBox = concreteEnum(program, "Option", {"Box<i32>"});
    const EnumDef* resIS = concreteEnum(program, "Result", {"i32", "str"});
    const EnumDef* unitI = concreteEnum(program, "Unit", {"i32"});
    check(optTmpl && optI && optS && optI64 && optBox && resIS && unitI,
          "generic enum method concrete instances present");
    if (!(optTmpl && optI && optS && optI64 && optBox && resIS && unitI)) return;
    checkEq(optI->templateOrigin, optTmplIdx, "Option<i32> template origin index");
    check(optI->typeParams.empty() && optI->methods.empty(),
          "Option<i32> clears template params/method storage");
    check(optTmpl->isGeneric() && !optTmpl->methods.empty(),
          "Option template retains methods");
    check(optI->methods.empty() && optS->methods.empty() && resIS->methods.empty(),
          "all concrete enum clones have empty method storage");

    const Function* unwrapI = methodClone(program, optI->id, "UnwrapOr");
    const Function* unwrapS = methodClone(program, optS->id, "UnwrapOr");
    const Function* unwrapI64 = methodClone(program, optI64->id, "UnwrapOr");
    const Function* scoreI = methodClone(program, optI->id, "Score");
    const Function* twiceI = methodClone(program, optI->id, "Twice");
    const Function* orElseI = methodClone(program, optI->id, "OrElse");
    const Function* wrapBoxI = methodClone(program, optI->id, "WrapBox");
    const Function* clearI = methodClone(program, optI->id, "Clear");
    const Function* factI = methodClone(program, optI->id, "Fact");
    const Function* mutualA = methodClone(program, optI->id, "MutualA");
    const Function* mutualB = methodClone(program, optI->id, "MutualB");
    const Function* resOrElse = methodClone(program, resIS->id, "OrElse");
    const Function* resKeep = methodClone(program, resIS->id, "Keep");
    const Function* unitIsA = methodClone(program, unitI->id, "IsA");
    const Function* unitFlip = methodClone(program, unitI->id, "Flip");
    check(unwrapI && unwrapS && unwrapI64 && scoreI && twiceI && orElseI && wrapBoxI &&
              clearI && factI && mutualA && mutualB && resOrElse && resKeep && unitIsA &&
              unitFlip,
          "expected generic enum method clones present");
    if (!(unwrapI && unwrapS && unwrapI64 && scoreI && twiceI && orElseI && wrapBoxI &&
          clearI && factI && mutualA && mutualB && resOrElse && resKeep && unitIsA &&
          unitFlip)) {
        return;
    }
    check(methodClone(program, optI->id, "Unused") == nullptr,
          "unused generic enum method never cloned");
    check(methodClone(program, optS->id, "Score") == nullptr,
          "Score not instantiated for Option<str>");
    checkEq(countMethodClones(program, optI->id, "UnwrapOr"), 1,
            "Option<i32>.UnwrapOr instantiated once");
    checkEq(countMethodClones(program, optI->id, "Twice"), 1, "Option<i32>.Twice instantiated once");
    checkEq(countMethodClones(program, optI->id, "Fact"), 1, "Option<i32>.Fact instantiated once");

    check(unwrapI->linkName() == "GS.Option$g1$I$UnwrapOr", "Option<i32>.UnwrapOr link name");
    check(unwrapS->linkName() == "GS.Option$g1$S$UnwrapOr", "Option<str>.UnwrapOr link name");
    check(unwrapI64->linkName() == "GS.Option$g1$L$UnwrapOr", "Option<i64>.UnwrapOr link name");
    check(resOrElse->linkName() == "GS.Result$g2$IS$OrElse", "Result<i32,str>.OrElse link name");
    check(unitIsA->linkName() == "GS.Unit$g1$I$IsA", "Unit<i32>.IsA link name");
    check(wrapBoxI->linkName() == "GS.Option$g1$I$WrapBox", "Option<i32>.WrapBox link name");
    check(genericEnumMethodLinkName(*optTmpl, {Type::I32}, "UnwrapOr", program) ==
              "GS.Option$g1$I$UnwrapOr",
          "genericEnumMethodLinkName direct encoding");
    check(genericEnumMethodLinkName(*optTmpl, {Type::I32, Type::I32}, "UnwrapOr", program) ==
              "GS.Option$g2$II$UnwrapOr",
          "genericEnumMethodLinkName arity encoding");
    check(genericEnumMethodLinkName(*optTmpl, {Type::I32}, "UnwrapOr", program) !=
              genericEnumMethodLinkName(*optTmpl, {Type::I32}, "Score", program),
          "generic enum method links differ by method name");
    check(genericEnumMethodLinkName(*optTmpl, {Type::I32}, "UnwrapOr", program) !=
              genericEnumMethodLinkName(*optTmpl, {Type::I64}, "UnwrapOr", program),
          "generic enum method links differ by owner type args");
    check(functionByLinkName(program, "GS.Option$g1$I$UnwrapOr") == unwrapI &&
              functionByLinkName(program, "GS.Result$g2$IS$OrElse") == resOrElse,
          "generic enum method links resolve unique clones");

    check(unwrapI->isMethod && unwrapI->ownerIsEnum && unwrapI->ownerName == "Option" &&
              unwrapI->ownerId == optI->id && !unwrapI->mutatesReceiver,
          "Option<i32>.UnwrapOr owner metadata");
    checkEq(unwrapI->params.size(), 2, "Option<i32>.UnwrapOr receiver plus fallback");
    if (unwrapI->params.size() == 2) {
        const Param& receiver = unwrapI->params[0];
        check(receiver.name == "this" && receiver.mode == Mode::In &&
                  receiver.type.isPayloadEnum() && receiver.type.enumId == optI->id,
              "Option<i32>.UnwrapOr hidden receiver In concrete payload enum");
        check(receiver.type.typeArgs.size() == 1 && receiver.type.typeArgs[0] == Type::I32,
              "Option<i32>.UnwrapOr receiver carries concrete type arg");
        check(unwrapI->params[1].name == "fallback" && unwrapI->params[1].mode == Mode::Value &&
                  unwrapI->params[1].type == Type::I32,
              "Option<i32>.UnwrapOr fallback substituted i32");
    }
    check(unwrapI->returnType == Type::I32, "Option<i32>.UnwrapOr return substituted i32");
    check(unwrapS->returnType == Type::Str && unwrapS->params.size() == 2 &&
              unwrapS->params[1].type == Type::Str,
          "Option<str>.UnwrapOr signature substituted str");
    check(unwrapI64->returnType == Type::I64 && unwrapI64->params.size() == 2 &&
              unwrapI64->params[1].type == Type::I64,
          "Option<i64>.UnwrapOr signature substituted i64");
    check(resOrElse->returnType == Type::I32 && resOrElse->params.size() == 2 &&
              resOrElse->params[1].type == Type::I32 &&
              resOrElse->params[0].type.enumId == resIS->id,
          "Result<i32,str>.OrElse signature substituted");

    const Expr* unwrapIMatch = returnedMatchInFunction(unwrapI);
    const Expr* unwrapSMatch = returnedMatchInFunction(unwrapS);
    check(unwrapIMatch && unwrapIMatch->matchArms.size() == 2 &&
              unwrapIMatch->matchArms[1].patterns.size() == 1 &&
              unwrapIMatch->matchArms[1].patterns[0].bindings.size() == 1 &&
              unwrapIMatch->matchArms[1].patterns[0].bindings[0].type == Type::I32 &&
              unwrapIMatch->matchArms[1].patterns[0].enumId == optI->id,
          "Option<i32>.UnwrapOr match pattern/binding substituted");
    check(unwrapSMatch && unwrapSMatch->matchArms.size() == 2 &&
              unwrapSMatch->matchArms[1].patterns.size() == 1 &&
              unwrapSMatch->matchArms[1].patterns[0].bindings.size() == 1 &&
              unwrapSMatch->matchArms[1].patterns[0].bindings[0].type == Type::Str,
          "Option<str>.UnwrapOr match binding substituted str");
    const Expr* resMatch = returnedMatchInFunction(resOrElse);
    check(resMatch && resMatch->matchArms.size() == 2 &&
              resMatch->matchArms[0].patterns[0].bindings[0].type == Type::I32 &&
              resMatch->matchArms[1].patterns[0].bindings[0].type == Type::Str,
          "Result<i32,str>.OrElse match bindings substituted");
    if (resMatch && resMatch->matchArms.size() == 2) {
        check(resMatch->matchArms[0].patterns[0].enumId == resIS->id &&
                  resMatch->matchArms[1].patterns[0].enumId == resIS->id,
              "Result<i32,str>.OrElse patterns concrete enum id");
    }

    const Function* tmplScore = nullptr;
    for (const auto& method : optTmpl->methods) {
        if (method && method->name == "Score") tmplScore = method.get();
    }
    const Expr* tmplScoreMatch = returnedMatchInFunction(tmplScore);
    const Expr* scoreMatch = returnedMatchInFunction(scoreI);
    check(tmplScoreMatch && tmplScoreMatch->matchArms[0].guard &&
              scoreMatch && scoreMatch->matchArms[0].guard,
          "generic enum method guard template and clone retained");
    if (tmplScoreMatch && scoreMatch && tmplScoreMatch->matchArms[0].guard &&
        scoreMatch->matchArms[0].guard) {
        const Expr* v = findGuardVar(*scoreMatch->matchArms[0].guard, "v");
        check(v && v->type == Type::I32, "Option<i32>.Score guard binding substituted i32");
        check(scoreMatch->matchArms[0].guard.get() != tmplScoreMatch->matchArms[0].guard.get(),
              "Option<i32>.Score guard clone independent of template");
    }

    const Expr* twiceCall = twiceI->body
                               ? findCallBySymbolInStmt(*twiceI->body, indexOf(unwrapI))
                               : nullptr;
    check(twiceCall && twiceCall->args.size() == 2 && twiceCall->args[0] &&
              twiceCall->args[0]->kind == Expr::Kind::Var &&
              twiceCall->args[0]->name == "this" && twiceCall->args[0]->mode == Mode::In,
          "Twice calls same-instance UnwrapOr with hidden receiver");
    check(factI->body && findCallBySymbolInStmt(*factI->body, indexOf(factI)) != nullptr,
          "Fact clone recursion reuses cached clone");
    check(mutualA->body && findCallBySymbolInStmt(*mutualA->body, indexOf(mutualB)) != nullptr &&
              mutualB->body &&
              findCallBySymbolInStmt(*mutualB->body, indexOf(mutualA)) != nullptr,
          "mutual generic enum method calls reuse cached clones");

    check(clearI->mutatesReceiver && clearI->params.size() == 1 &&
              clearI->params[0].mode == Mode::Ref,
          "Clear clone mut Ref receiver");
    const Expr* clearAssign = clearI->body ? findThisAssignmentInStmt(*clearI->body) : nullptr;
    check(clearAssign && clearAssign->b &&
              clearAssign->b->kind == Expr::Kind::EnumConstruct &&
              clearAssign->b->enumId == optI->id && clearAssign->b->variant == 0,
          "Clear clone assigns concrete Option<i32>.None to this");
    check(unitIsA->params.size() == 1 && unitIsA->params[0].type.kind == Type::Kind::Enum &&
              unitIsA->params[0].type.enumId == unitI->id &&
              unitIsA->params[0].type.typeArgs.size() == 1 &&
              unitIsA->params[0].type.typeArgs[0] == Type::I32,
          "Unit<i32>.IsA scalar generic enum receiver");
    check(unitFlip->mutatesReceiver && unitFlip->params.size() == 1 &&
              unitFlip->params[0].mode == Mode::Ref,
          "Unit<i32>.Flip mut Ref receiver");

    const StructDef* boxI = concreteStruct(program, "Box", {"i32"});
    const Function* boxGet = boxI ? methodClone(program, boxI->id, "Get") : nullptr;
    check(boxGet && boxGet->linkName() == "GS.Box$g1$I$Get",
          "struct generic method clone present for link collision check");
    if (boxGet) {
        check(unwrapI->linkName() != boxGet->linkName() &&
                  resOrElse->linkName() != boxGet->linkName(),
              "generic enum method link names differ from generic struct method links");
    }
    check(optBox != nullptr, "Option<Box<i32>> concrete instance present");

    expectClean("unused invalid generic enum method body not checked", R"(
namespace Good;
using std;
public enum Option<T> {
    None, Some(T),
    public str Broken() => match (this) { Option.None => "x", Option.Some(v) => v, };
    public T UnwrapOr(T fallback) => match (this) {
        Option.None => fallback,
        Option.Some(v) => v,
    };
}
public i32 Main() {
    Option<i32> o = Option::<i32>.Some(1);
    return o.UnwrapOr(0);
}
)");
    expectClean("per-instance generic enum method valid selection", R"(
namespace Good;
using std;
public enum Option<T> {
    None, Some(T),
    public i32 Score(i32 bonus) => match (this) {
        Option.Some(v) if v > bonus => 1,
        Option.Some(v) => 0,
        Option.None => -1,
    };
    public i32 TextScore() => match (this) {
        Option.Some(v) => Str.Length(v),
        Option.None => -1,
    };
    public T UnwrapOr(T fallback) => match (this) {
        Option.None => fallback,
        Option.Some(v) => v,
    };
}
public i32 Main() {
    Option<i32> a = Option::<i32>.Some(2);
    Option<str> s = Option::<str>.Some("abc");
    return a.Score(1) + s.TextScore() +
           (a.UnwrapOr(0) > 0 ? 1 : 0) + (s.UnwrapOr("x") == "abc" ? 1 : 0);
}
)");
    expectCode("invalid generic enum method body per instantiation", R"(
namespace Bad;
using std;
public enum Option<T> {
    None, Some(T),
    public str AsText() => match (this) {
        Option.None => "x",
        Option.Some(v) => v,
    };
}
public i32 Main() {
    Option<i32> o = Option::<i32>.Some(1);
    str s = o.AsText();
    return 0;
}
)", "E0310");
    expectCode("invalid generic enum method guard per instantiation", R"(
namespace Bad;
using std;
public enum Option<T> {
    None, Some(T),
    public i32 Score() => match (this) {
        Option.Some(v) if v > 0 => 1,
        Option.Some(v) => 2,
        Option.None => 0,
    };
}
public i32 Main() {
    Option<str> o = Option::<str>.Some("x");
    return o.Score();
}
)", "E0311");
}

void testCodegenReachabilityExportsAndMain() {
    const std::string source = R"(
namespace CG;
using std;
public enum Color {
    Red, Green,
    public i32 Code() => match (this) { Color.Red => 0, Color.Green => 1, };
    public mut void Set(Color c) { this = c; }
    public i32 Main() => 5;
}
public enum Shape {
    Dot(i32), Empty,
    public i32 Score() => match (this) {
        Shape.Dot(n) => n,
        Shape.Empty => -1,
    };
    public mut void Clear() { this = Shape.Empty; }
    public i32 Dead() => 99;
}
public enum Option<T> {
    None, Some(T),
    public T UnwrapOr(T f) => match (this) {
        Option.None => f,
        Option.Some(v) => v,
    };
    public Option<T> Unused() => this;
}
public struct Holder {
    public Color Mode;
    public Shape Body;
}
private i64 DeadGeneric(i64 x) {
    Option<i64> o = Option::<i64>.Some(x);
    return o.UnwrapOr(0);
}
export i32 EnumApi(i32 x) {
    mut Color c = Color.Red;
    c.Set(Color.Green);
    Shape s = Shape.Dot(x);
    Option<i32> o = Option::<i32>.Some(x);
    Holder h = Holder(c, s);
    return c.Code() + h.Body.Score() + o.UnwrapOr(0) + c.Main();
}
public i32 Main() {
    mut Color c = Color.Red;
    c.Set(Color.Green);
    Shape s = Shape.Dot(2);
    Option<i32> o = Option::<i32>.Some(3);
    return c.Code() + s.Score() + o.UnwrapOr(0) + c.Main();
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "enum method codegen source analyzes cleanly");
    if (diags.hasErrors()) {
        printErrors(diags);
        return;
    }
    const Function* colorSet = findMethod(program, "Color", "Set");
    const Function* colorCode = findMethod(program, "Color", "Code");
    const Function* colorMain = findMethod(program, "Color", "Main");
    const Function* shapeScore = findMethod(program, "Shape", "Score");
    const Function* shapeClear = findMethod(program, "Shape", "Clear");
    const Function* shapeDead = findMethod(program, "Shape", "Dead");
    const Function* freeMain = findFree(program, "Main");
    check(colorSet && colorCode && colorMain && shapeScore && shapeClear && shapeDead && freeMain,
          "all concrete enum methods and free Main present");
    if (!(colorSet && colorCode && colorMain && shapeScore && shapeClear && shapeDead && freeMain)) {
        return;
    }
    check(colorMain->isMethod && colorMain->ownerIsEnum &&
              colorMain->linkName() == "CG.Color$Main",
          "enum method named Main is internal method, not free Main");
    check(!freeMain->isMethod && freeMain->linkName() == "CG.Main",
          "free Main remains entry point candidate");
    const Function* deadClone = functionByLinkName(program, "CG.Option$g1$L$UnwrapOr");
    const Function* liveClone = functionByLinkName(program, "CG.Option$g1$I$UnwrapOr");
    check(deadClone != nullptr, "DeadGeneric causes Option<i64>.UnwrapOr clone before codegen");
    check(liveClone != nullptr, "reachable Option<i32>.UnwrapOr clone exists");
    const EnumDef* optI = concreteEnum(program, "Option", {"i32"});
    const EnumDef* optI64 = concreteEnum(program, "Option", {"i64"});
    check(optI && optI64, "Option<i32>/Option<i64> concrete instances present");
    if (optI && optI64) {
        check(methodClone(program, optI->id, "Unused") == nullptr &&
                  methodClone(program, optI64->id, "Unused") == nullptr,
              "unused generic enum template methods produce no clones");
    }
    const EnumDef* optTmpl = templateEnum(program, "Option");
    check(optTmpl != nullptr && !optTmpl->methods.empty(),
          "unused template methods remain retained on generic enum template");

    for (Target target : {Target::LinuxX64, Target::WindowsX64}) {
        const std::string targetName = target == Target::LinuxX64 ? "linux" : "windows";
        std::vector<std::string> exports;
        const std::set<std::string> symbols =
            codegenSymbols(program, target, false, targetName + " executable", &exports);
        check(exports.empty(), targetName + " executable exports nothing");
        check(symbols.count("CG.Main") == 1, targetName + " free Main symbol emitted");
        check(symbols.count("CG.Color$Code") == 1, targetName + " Color.Code symbol emitted");
        check(symbols.count("CG.Color$Set") == 1, targetName + " Color.Set symbol emitted");
        check(symbols.count("CG.Color$Main") == 1, targetName + " Color.Main method symbol emitted");
        check(symbols.count("CG.Shape$Score") == 1, targetName + " Shape.Score symbol emitted");
        check(symbols.count("CG.Option$g1$I$UnwrapOr") == 1,
              targetName + " Option<i32>.UnwrapOr symbol emitted");
        check(symbols.count("CG.Option$g1$L$UnwrapOr") == 0,
              targetName + " unreachable Option<i64>.UnwrapOr absent");
        check(symbols.count("CG.DeadGeneric") == 0, targetName + " dead function absent");
        check(symbols.count("CG.Shape$Clear") == 0,
              targetName + " uncalled Shape.Clear method absent");
        check(symbols.count("CG.Shape$Dead") == 0,
              targetName + " uncalled Shape.Dead method absent");
        check(symbols.count("CG.Option$g1$I$Unused") == 0,
              targetName + " unused generic enum method absent");
        check(symbols.count("CG.Option$g1$L$Unused") == 0,
              targetName + " unused generic enum method second instance absent");
        for (const auto& name : symbols) {
            check(name.find("Option<T>") == std::string::npos &&
                      name.find("Unused") == std::string::npos,
                  targetName + " no template/unused generic enum symbol: " + name);
        }

        std::vector<std::string> sharedExports;
        const std::set<std::string> sharedSymbols =
            codegenSymbols(program, target, true, targetName + " shared", &sharedExports);
        check(sharedExports.size() == 1 && sharedExports.front() == "EnumApi",
              targetName + " shared wrapper exports only plain EnumApi");
        check(sharedSymbols.count("CG.EnumApi") == 1, targetName + " shared EnumApi emitted");
        check(sharedSymbols.count("CG.Main") == 0,
              targetName + " shared build does not emit free Main");
        check(sharedSymbols.count("CG.Color$Main") == 1,
              targetName + " shared internal Color.Main method emitted");
        check(sharedSymbols.count("CG.Color$Code") == 1 &&
                  sharedSymbols.count("CG.Color$Set") == 1 &&
                  sharedSymbols.count("CG.Shape$Score") == 1 &&
                  sharedSymbols.count("CG.Option$g1$I$UnwrapOr") == 1,
              targetName + " shared internal enum method symbols emitted");
        check(sharedSymbols.count("CG.Option$g1$L$UnwrapOr") == 0 &&
                  sharedSymbols.count("CG.Shape$Dead") == 0 &&
                  sharedSymbols.count("CG.Shape$Clear") == 0,
              targetName + " shared unreachable enum methods absent");
        check(sharedSymbols.count("CG.Option$g1$L$Unused") == 0 &&
                  sharedSymbols.count("CG.Option$g1$I$Unused") == 0,
              targetName + " shared unused generic enum methods absent");
    }
}

} // namespace

int main() {
    testConcreteMetadataAndParsing();
    testLookupRewriteAndImplicitFields();
    testPayloadMethodMatchBindingsAndGuards();
    testDiagnostics();
    testGenericSubstitutionCacheAndPerInstance();
    testCodegenReachabilityExportsAndMain();
    if (failures != 0) {
        std::cerr << failures << " enum method unit check(s) failed\n";
    }
    return failures == 0 ? 0 : 1;
}
