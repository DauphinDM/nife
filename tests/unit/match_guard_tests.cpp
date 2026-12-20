#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "frontend/sema.h"
#include "support/diagnostics.h"

#include <cstdint>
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

Program parseOnly(const std::string& source, Diagnostics& diags) {
    Lexer lexer(source, diags);
    auto tokens = lexer.lex();
    Parser parser(std::move(tokens), diags);
    return parser.parse();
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

const Diagnostic* findDiagnostic(const Diagnostics& diags, std::string_view code) {
    for (const auto& d : diags.items()) {
        if (d.code == code) return &d;
    }
    return nullptr;
}

bool hasCode(const Diagnostics& diags, std::string_view code) {
    return findDiagnostic(diags, code) != nullptr;
}

std::size_t countCode(const Diagnostics& diags, std::string_view code) {
    std::size_t count = 0;
    for (const auto& d : diags.items()) {
        if (d.code == code) ++count;
    }
    return count;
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
    if (!hasCode(diags, code)) {
        std::cerr << "  in " << label << ":\n";
        printErrors(diags);
    }
}

void expectOne(const std::string& label, const std::string& source, std::string_view code) {
    Diagnostics diags;
    analyze(source, diags);
    check(diags.errorCount() == 1 && hasCode(diags, code),
          label + " should report only " + std::string(code));
    if (diags.errorCount() != 1 || !hasCode(diags, code)) {
        std::cerr << "  in " << label << ":\n";
        printErrors(diags);
    }
}

const Function* findFree(const Program& program, std::string_view name) {
    for (const auto& fn : program.functions) {
        if (fn && !fn->isMethod && fn->name == name) return fn.get();
    }
    return nullptr;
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

std::vector<const Stmt*> matchesIn(const Function& fn) {
    std::vector<const Stmt*> matches;
    if (!fn.body) return matches;
    std::vector<const Stmt*> stmts;
    collectStmts(*fn.body, stmts);
    for (const Stmt* stmt : stmts) {
        if (stmt->kind == Stmt::Kind::Match) matches.push_back(stmt);
    }
    return matches;
}

const Expr* returnedMatchExpr(const Function& fn) {
    if (!fn.body) return nullptr;
    std::vector<const Stmt*> stmts;
    collectStmts(*fn.body, stmts);
    for (const Stmt* stmt : stmts) {
        if (stmt->kind == Stmt::Kind::Return && stmt->expr &&
            stmt->expr->kind == Expr::Kind::Match) {
            return stmt->expr.get();
        }
    }
    return nullptr;
}

const Expr* findVarExpr(const Expr& e, std::string_view name) {
    if (e.kind == Expr::Kind::Var && e.name == name) return &e;
    if (e.a) {
        if (const Expr* found = findVarExpr(*e.a, name)) return found;
    }
    if (e.b) {
        if (const Expr* found = findVarExpr(*e.b, name)) return found;
    }
    if (e.c) {
        if (const Expr* found = findVarExpr(*e.c, name)) return found;
    }
    for (const auto& arg : e.args) {
        if (!arg) continue;
        if (const Expr* found = findVarExpr(*arg, name)) return found;
    }
    for (const auto& arm : e.matchArms) {
        if (arm.guard) {
            if (const Expr* found = findVarExpr(*arm.guard, name)) return found;
        }
        if (arm.body) {
            if (const Expr* found = findVarExpr(*arm.body, name)) return found;
        }
    }
    return nullptr;
}

const std::string prelude = R"(
namespace Guards;
using std;
public enum Color { Red, Green, Blue }
public enum Result { Ok(i32, str), Err(i32), None }
public struct Point { public i32 X; public i32 Y; }
private bool Flag() => true;
private void Noop() {}
private i32 Bump(ref i32 v) { v = v + 1; return v; }
)";

void testParserAst() {
    const std::string source = prelude + R"(
private i32 Statement(Result r, Color c) {
    mut i32 total = 7;
    match (r) {
        Result.Ok(n, text) if n > 0 && Str.Length(text) > 1 => { total = total + n; }
        Result.Ok(n, text) if n > 10 || Flag() => { total = total + n + 1; }
        Result.Ok(n, text) => { total = total + n + 2; }
        Result.Err(code) if code < 0 || (Flag() && code == 0) => { total = 100 + code; }
        Result.Err(code) => { total = total + code; }
        Result.None if Flag() => { total = -1; }
        Result.None => { total = 0; }
    }
    match (c) {
        Color.Red, Color.Green if Flag() => return 10;
        Color.Red, Color.Green => return 30;
        Color.Blue if (c == Color.Blue) => return 20;
        Color.Blue => return 40;
    }
    return total;
}
private i32 Expression(Result r) => match (r) {
    Result.Ok(n, s) if n > 0 && Str.Length(s) > 0 => n + Str.Length(s),
    Result.Ok(n, s) if n == 0 => 100,
    Result.Ok(n, s) => n,
    Result.Err(e) if e == 0 => -1,
    Result.Err(e) => e,
    Result.None if Flag() => -2,
    Result.None => -3,
};
private bool NestedGuard(Result r, Color c) => match (c) {
    Color.Red if match (r) {
        Result.Ok(n, s) => n > 0 && Str.Length(s) > 0,
        Result.Err(e) => e < 0,
        Result.None => false,
    } => true,
    Color.Green, Color.Blue if Flag() => false,
    else => false,
};
private i32 ShadowGuard(Result r) {
    bool s = false;
    i32 n = 100;
    match (r) {
        Result.Ok(n, s) if Str.Length(s) == 2 && n > 0 => { return n; }
        Result.Ok(n, s) if n == 0 => { return 10; }
        Result.Ok(n, s) => { return n + 1; }
        Result.Err(n) if n < 0 => { return n; }
        Result.Err(n) => { return n + 2; }
        Result.None => { return 0; }
    }
}
public i32 Main() => 0;
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "guarded parser source should analyze cleanly");
    if (diags.hasErrors()) {
        printErrors(diags);
        return;
    }

    const Function* stmtFn = findFree(program, "Statement");
    check(stmtFn != nullptr, "Statement function present");
    if (stmtFn) {
        const std::vector<const Stmt*> matches = matchesIn(*stmtFn);
        checkEq(matches.size(), 2, "Statement has two match statements");
        if (matches.size() == 2) {
            const Stmt& stmtMatch = *matches[0];
            checkEq(stmtMatch.arms.size(), 7, "statement match arm count");
            if (stmtMatch.arms.size() == 7) {
                const MatchArm& guardedOk = stmtMatch.arms[0];
                check(guardedOk.guard && guardedOk.guard->kind == Expr::Kind::Binary &&
                          guardedOk.guard->op == TokenKind::AmpAmp,
                      "statement Ok guard is logical conjunction");
                check(guardedOk.patterns.size() == 1 && guardedOk.patterns[0].hasBindingList &&
                          guardedOk.patterns[0].bindings.size() == 2,
                      "statement guarded Ok pattern keeps bindings");
                check(stmtMatch.arms[1].guard &&
                          stmtMatch.arms[1].guard->kind == Expr::Kind::Binary &&
                          stmtMatch.arms[1].guard->op == TokenKind::PipePipe,
                      "statement second guarded Ok arm guard");
                check(!stmtMatch.arms[2].guard, "statement unguarded Ok arm has no guard");
                check(stmtMatch.arms[3].guard &&
                          stmtMatch.arms[3].guard->kind == Expr::Kind::Binary &&
                          stmtMatch.arms[3].guard->op == TokenKind::PipePipe,
                      "statement Err guard is logical disjunction");
                check(!stmtMatch.arms[4].guard, "statement unguarded Err arm has no guard");
                check(stmtMatch.arms[5].guard && stmtMatch.arms[5].guard->kind == Expr::Kind::Call &&
                          stmtMatch.arms[5].guard->name == "Flag",
                      "statement None guard is call expression");
                check(!stmtMatch.arms[6].guard, "statement unguarded None arm has no guard");
            }
            const Stmt& colorMatch = *matches[1];
            checkEq(colorMatch.arms.size(), 4, "multi-pattern guard arm count");
            if (colorMatch.arms.size() == 4) {
                check(colorMatch.arms[0].patterns.size() == 2 && colorMatch.arms[0].guard &&
                          colorMatch.arms[0].guard->kind == Expr::Kind::Call,
                      "multi-pattern statement guard attaches to whole arm");
                check(colorMatch.arms[1].patterns.size() == 2 && !colorMatch.arms[1].guard,
                      "multi-pattern unguarded arm keeps two patterns");
                check(colorMatch.arms[2].guard &&
                          colorMatch.arms[2].guard->kind == Expr::Kind::Binary &&
                          colorMatch.arms[2].guard->op == TokenKind::EqEq,
                      "parenthesized statement guard");
            }
        }
    }

    const Function* exprFn = findFree(program, "Expression");
    check(exprFn != nullptr, "Expression function present");
    if (exprFn) {
        const Expr* match = returnedMatchExpr(*exprFn);
        check(match != nullptr, "Expression returns match expression");
        if (match) {
            checkEq(match->matchArms.size(), 7, "expression match arm count");
            if (match->matchArms.size() == 7) {
                const MatchExprArm& first = match->matchArms[0];
                check(first.guard && first.guard->kind == Expr::Kind::Binary &&
                          first.guard->op == TokenKind::AmpAmp,
                      "expression guarded arm guard kind");
                check(first.patterns.size() == 1 && first.patterns[0].hasBindingList,
                      "expression guarded arm bindings");
                check(match->matchArms[1].guard &&
                          match->matchArms[1].guard->kind == Expr::Kind::Binary &&
                          match->matchArms[1].guard->op == TokenKind::EqEq,
                      "expression second guard");
                check(!match->matchArms[2].guard, "expression unguarded Ok arm");
                check(match->matchArms[3].guard &&
                          match->matchArms[3].guard->kind == Expr::Kind::Binary,
                      "expression Err guard");
                check(!match->matchArms[4].guard, "expression unguarded Err arm");
                check(match->matchArms[5].guard &&
                          match->matchArms[5].guard->kind == Expr::Kind::Call,
                      "expression None guard");
                check(!match->matchArms[6].guard, "expression unguarded None arm");
            }
        }
    }

    const Function* nestedFn = findFree(program, "NestedGuard");
    check(nestedFn != nullptr, "NestedGuard function present");
    if (nestedFn) {
        const Expr* match = returnedMatchExpr(*nestedFn);
        check(match != nullptr && match->matchArms.size() == 3, "nested guard outer match");
        if (match && match->matchArms.size() == 3) {
            const MatchExprArm& arm = match->matchArms[0];
            check(arm.guard && arm.guard->kind == Expr::Kind::Match,
                  "nested match guard expression kind");
            if (arm.guard) {
                check(arm.guard->type == Type::Bool, "nested match guard resolves bool");
                check(arm.guard->matchArms.size() == 3 && arm.guard->exhaustive,
                      "nested match guard inner arms and exhaustiveness");
            }
            check(match->matchArms[1].patterns.size() == 2 && match->matchArms[1].guard,
                  "multi-pattern expression guard");
        }
    }

    const Function* shadowFn = findFree(program, "ShadowGuard");
    check(shadowFn != nullptr, "ShadowGuard function present");
    if (shadowFn) {
        const std::vector<const Stmt*> matches = matchesIn(*shadowFn);
        check(matches.size() == 1, "ShadowGuard has one match statement");
        if (matches.size() == 1 && !matches[0]->arms.empty()) {
            const MatchArm& arm = matches[0]->arms[0];
            check(arm.guard != nullptr, "ShadowGuard guard present");
            if (arm.guard && arm.patterns.size() == 1 &&
                arm.patterns[0].bindings.size() == 2) {
                const Expr* guardN = findVarExpr(*arm.guard, "n");
                const Expr* guardS = findVarExpr(*arm.guard, "s");
                check(guardN && guardN->symbol == arm.patterns[0].bindings[0].slot,
                      "guard n resolves to pattern binding slot");
                check(guardS && guardS->symbol == arm.patterns[0].bindings[1].slot,
                      "guard s resolves to shadowing pattern binding slot");
                std::vector<const Stmt*> stmts;
                collectStmts(*shadowFn->body, stmts);
                int outerNSlot = -1;
                for (const Stmt* s : stmts) {
                    if (s->kind == Stmt::Kind::VarDecl && s->name == "n") outerNSlot = s->localSlot;
                }
                check(guardN && outerNSlot >= 0 && guardN->symbol != outerNSlot,
                      "guard skips shadowed outer local");
            }
        }
    }
}

void testParserGuardErrors() {
    const std::string header = "namespace Bad; public enum Color { Red, Green }\n";
    {
        Diagnostics diags;
        Program program = parseOnly(header +
            "private i32 F(Color c) { match (c) { Color.Red => return 0; "
            "else if true => return 1; } } public i32 Main() => 0;", diags);
        check(hasCode(diags, "E0434"), "else guard reports E0434");
        checkEq(countCode(diags, "E0434"), 1, "else guard reports one E0434");
        const Function* fn = findFree(program, "F");
        const std::vector<const Stmt*> matches = fn ? matchesIn(*fn) : std::vector<const Stmt*>{};
        check(matches.size() == 1 && matches[0]->arms.size() == 2,
              "else guard parser keeps two arms");
        if (matches.size() == 1 && matches[0]->arms.size() == 2) {
            const MatchArm& arm = matches[0]->arms[1];
            check(arm.isElse && !arm.guard, "else guard is discarded");
        }
    }
    {
        Diagnostics diags;
        Program program = parseOnly(header +
            "private i32 F(Color c) => match (c) { Color.Red => 1, else if true => 0 };", diags);
        check(hasCode(diags, "E0434"), "expression else guard reports E0434");
        const Function* fn = findFree(program, "F");
        const Expr* match = fn ? returnedMatchExpr(*fn) : nullptr;
        check(match && match->matchArms.size() == 2 && match->matchArms[1].isElse &&
                  !match->matchArms[1].guard,
              "expression else guard is discarded");
    }
    {
        Diagnostics diags;
        Program program = parseOnly(header +
            "private i32 F(Color c) { match (c) { Color.Red if => return 0; "
            "else => return 1; } } public i32 Main() => 0;", diags);
        check(hasCode(diags, "E0201"), "statement missing guard expression reports E0201");
        const Function* fn = findFree(program, "F");
        const std::vector<const Stmt*> matches = fn ? matchesIn(*fn) : std::vector<const Stmt*>{};
        check(matches.size() == 1 && !matches[0]->arms.empty() && !matches[0]->arms[0].guard,
              "missing statement guard leaves guard empty");
    }
    {
        Diagnostics diags;
        Program program = parseOnly(header +
            "private i32 F(Color c) => match (c) { Color.Red if => 1, else => 0 };", diags);
        check(hasCode(diags, "E0201"), "expression missing guard expression reports E0201");
        const Function* fn = findFree(program, "F");
        const Expr* match = fn ? returnedMatchExpr(*fn) : nullptr;
        check(match && !match->matchArms.empty() && !match->matchArms[0].guard,
              "missing expression guard leaves guard empty");
    }
    {
        Diagnostics diags;
        parseOnly(header +
            "private i32 F(Color c) { match (c) { Color.Red if true Color.Green => return 0; "
            "else => return 1; } return 2; } public i32 Main() => 0;", diags);
        check(hasCode(diags, "E0200"), "missing arrow after parsed guard reports E0200");
    }
    {
        Diagnostics diags;
        parseOnly(header +
            "private i32 F(Color c) => match (c) { Color.Red if true Color.Green => 0, "
            "else => 1 }; public i32 Main() => 0;", diags);
        check(hasCode(diags, "E0200"), "expression missing arrow after guard reports E0200");
    }
}

void testSemaCoverageAndTypes() {
    expectClean("guarded statement and expression matches", prelude + R"(
private i32 Pick(Result r, Color c) {
    mut i32 out = 0;
    match (r) {
        Result.Ok(n, s) if n > 10 => { out = n + 50; }
        Result.Ok(n, s) if n > 0 => { out = n + Str.Length(s); }
        Result.Ok(n, s) => { out = n; }
        Result.Err(e) if e == 0 => { out = -1; }
        Result.Err(e) => { out = e; }
        Result.None if c == Color.Blue => { out = 7; }
        Result.None => { out = 0; }
    }
    match (c) {
        Color.Red, Color.Green if Flag() => return out + 1;
        Color.Red, Color.Green => return out + 2;
        Color.Blue if c == Color.Blue => return out + 3;
        Color.Blue => return out + 4;
    }
    return out;
}
private i32 Expr(Result r) => match (r) {
    Result.Ok(n, s) if n > 0 => n + Str.Length(s),
    Result.Ok(n, s) => n,
    Result.Err(e) if e == 0 => -1,
    Result.Err(e) => e,
    Result.None if Flag() => 0,
    Result.None => 1,
};
public i32 Main() => Pick(Result.Ok(1, "ab"), Color.Red) + Expr(Result.None);
)");

    expectClean("multiple guarded arms for one variant", prelude + R"(
private i32 Pick(Result r) => match (r) {
    Result.Ok(n, s) if n > 10 => n,
    Result.Ok(n, s) if n > 5 => n + 1,
    Result.Ok(n, s) if n > 0 => n + 2,
    Result.Ok(n, s) => n + 3,
    Result.Err(e) if e < 0 => 0,
    Result.Err(e) => e,
    Result.None => -1,
};
public i32 Main() => Pick(Result.None);
)");

    expectClean("guarded plus else and guarded plus unguarded coverage", prelude + R"(
private i32 ByElse(Color c) => match (c) {
    Color.Red if Flag() => 1,
    Color.Green if Flag() => 2,
    else => 3,
};
private i32 ByUnguarded(Color c) => match (c) {
    Color.Red if Flag() => 1,
    Color.Red => 2,
    Color.Green if Flag() => 3,
    Color.Green => 4,
    Color.Blue => 5,
};
public i32 Main() => ByElse(Color.Blue) + ByUnguarded(Color.Green);
)");

    expectClean("guard reads fields, parameters, outer locals and shadowed bindings", prelude + R"(
public struct Holder {
    public i32 Limit;
    public i32 Score(Result r, i32 bonus) {
        i32 outer = 4;
        return match (r) {
            Result.Ok(n, s) if n <= Limit && n + bonus + outer > 0 && Str.Length(s) > 0 => n,
            Result.Ok(n, s) if n == 0 => 100,
            Result.Ok(n, s) => n + 1,
            Result.Err(e) if e + bonus <= Limit => e,
            Result.Err(e) => e - 1,
            Result.None => outer + bonus + Limit,
        };
    }
}
private i32 Shadow(Result r) {
    bool s = false;
    i32 n = 99;
    return match (r) {
        Result.Ok(n, s) if Str.Length(s) == 2 && n > 0 => n,
        Result.Ok(n, s) if n == 0 => 10,
        Result.Ok(n, s) => n + 1,
        Result.Err(n) if n < 0 => n,
        Result.Err(n) => n + 2,
        Result.None => 0,
    };
}
public i32 Main() { Holder h = Holder(10); return h.Score(Result.Ok(1, "ab"), 2) + Shadow(Result.None); }
)");

    expectClean("guard assignment to outer mutable local", prelude + R"(
private i32 MutateOuter(Color c) {
    mut i32 n = 1;
    match (c) {
        Color.Red if (n = n + 1) > 1 => { return n; }
        else => { return n + 10; }
    }
}
public i32 Main() => MutateOuter(Color.Red);
)");

    const std::string badGuardPrelude = prelude + R"(
private buffer MakeBuffer() => Buffer.New(4);
private i32 Pick(Color c) => match (c) {
)";
    expectCode("integer guard is not bool",
               badGuardPrelude + "Color.Red if 1 => 1, else => 0 };\npublic i32 Main() => Pick(Color.Red);",
               "E0310");
    expectCode("string guard is not bool",
               badGuardPrelude + "Color.Red if \"yes\" => 1, else => 0 };\npublic i32 Main() => Pick(Color.Red);",
               "E0310");
    expectCode("void guard is not bool",
               badGuardPrelude + "Color.Red if Noop() => 1, else => 0 };\npublic i32 Main() => Pick(Color.Red);",
               "E0310");
    expectCode("buffer guard is not bool",
               badGuardPrelude + "Color.Red if MakeBuffer() => 1, else => 0 };\npublic i32 Main() => Pick(Color.Red);",
               "E0310");
    expectCode("struct guard is not bool",
               badGuardPrelude + "Color.Red if Point(1, 2) => 1, else => 0 };\npublic i32 Main() => Pick(Color.Red);",
               "E0310");
    expectCode("enum guard is not bool",
               badGuardPrelude + "Color.Red if Color.Green => 1, else => 0 };\npublic i32 Main() => Pick(Color.Red);",
               "E0310");
    expectCode("uncompared view guard is not bool",
               prelude + R"(
private i32 Pick(Color c) {
    Point p = Point(1, 2);
    in Point pv = p;
    return match (c) {
        Color.Red if pv => 1,
        else => 0,
    };
}
public i32 Main() => Pick(Color.Red);
)",
               "E0310");

    {
        Diagnostics diags;
        Program program = analyze(prelude + R"(
private i32 Pick(Color c) => match (c) {
    Color.Red if 1 => 5,
    else => "bad",
};
public i32 Main() => Pick(Color.Red);
)", diags);
        checkEq(countCode(diags, "E0310"), 2,
                "bad guard type still checks arm body and reports both mismatches");
        const Function* fn = findFree(program, "Pick");
        const Expr* match = fn ? returnedMatchExpr(*fn) : nullptr;
        check(match && match->type == Type::I32,
              "bad guard type does not corrupt match expression result type");
    }
    {
        Diagnostics diags;
        Program program = analyze(prelude + R"(
private i32 Pick(Color c) => match (c) {
    Color.Red if 1 => 5,
    else => 6,
};
public i32 Main() => Pick(Color.Red);
)", diags);
        checkEq(countCode(diags, "E0310"), 1, "bad guard only reports E0310");
        const Function* fn = findFree(program, "Pick");
        const Expr* match = fn ? returnedMatchExpr(*fn) : nullptr;
        check(match && match->type == Type::I32 && match->exhaustive,
              "valid body result typing survives bad guard");
    }

    expectCode("guarded-only statement match is non-exhaustive", prelude + R"(
private i32 Pick(Color c) {
    match (c) {
        Color.Red if Flag() => return 1;
        Color.Green => return 2;
        Color.Blue => return 3;
    }
    return 0;
}
public i32 Main() => Pick(Color.Red);
)", "E0423");
    {
        Diagnostics diags;
        analyze(prelude + R"(
private i32 Pick(Color c) {
    match (c) {
        Color.Red if Flag() => return 1;
        Color.Green => return 2;
        Color.Blue => return 3;
    }
    return 0;
}
public i32 Main() => Pick(Color.Red);
)", diags);
        const Diagnostic* diag = findDiagnostic(diags, "E0423");
        check(diag != nullptr, "guarded-only non-exhaustive reports E0423");
        if (diag) {
            check(diag->message.find("missing Red") != std::string::npos &&
                      diag->message.find("Green") == std::string::npos &&
                      diag->message.find("Blue") == std::string::npos,
                  "guarded-only variant remains listed as missing");
        }
    }
    expectCode("guarded-only expression match is non-exhaustive", prelude + R"(
private i32 Pick(Color c) => match (c) {
    Color.Red if Flag() => 1,
    Color.Green => 2,
    Color.Blue => 3,
};
public i32 Main() => Pick(Color.Red);
)", "E0423");

    expectOne("guarded pattern after unconditional coverage is unreachable", prelude + R"(
private i32 Pick(Color c) => match (c) {
    Color.Red => 1,
    Color.Red if Flag() => 2,
    else => 3,
};
public i32 Main() => Pick(Color.Red);
)", "E0422");
    expectOne("duplicate variant within one guarded arm", prelude + R"(
private i32 Pick(Color c) => match (c) {
    Color.Red, Color.Red if Flag() => 1,
    else => 2,
};
public i32 Main() => Pick(Color.Red);
)", "E0422");
    expectCode("guarded pattern after else is unreachable", prelude + R"(
private i32 Pick(Color c) {
    match (c) {
        Color.Red => return 0;
        else => return 1;
        Color.Green if Flag() => return 2;
    }
    return 3;
}
public i32 Main() => Pick(Color.Red);
)", "E0422");

    expectOne("guard binding assignment is immutable", prelude + R"(
private i32 Pick(Result r) => match (r) {
    Result.Ok(x, s) if (x = 1) == 1 => x,
    Result.Ok(x, s) => x,
    Result.Err(e) => e,
    Result.None => 0,
};
public i32 Main() => Pick(Result.None);
)", "E0320");
    expectOne("guard binding ref borrow is immutable", prelude + R"(
private i32 Pick(Result r) => match (r) {
    Result.Ok(x, s) if Bump(ref x) > 0 => 100,
    Result.Ok(x, s) => x,
    Result.Err(e) => e,
    Result.None => 0,
};
public i32 Main() => Pick(Result.None);
)", "E0362");

    expectClean("alwaysReturns with guarded arm and unguarded coverage", prelude + R"(
private i32 Pick(Color c) {
    match (c) {
        Color.Red if Flag() => return 1;
        Color.Red => return 2;
        Color.Green => return 3;
        Color.Blue => return 4;
    }
}
public i32 Main() => Pick(Color.Red);
)");
    expectClean("alwaysReturns with guarded arm and else", prelude + R"(
private i32 Pick(Color c) {
    match (c) {
        Color.Red if Flag() => return 1;
        else => return 2;
    }
}
public i32 Main() => Pick(Color.Red);
)");
    {
        Diagnostics diags;
        analyze(prelude + R"(
private i32 Pick(Color c) {
    match (c) {
        Color.Red if Flag() => return 1;
        Color.Green => return 2;
        Color.Blue => return 3;
    }
}
public i32 Main() => Pick(Color.Red);
)", diags);
        check(hasCode(diags, "E0423") && hasCode(diags, "E0340"),
              "guarded-only coverage rejects alwaysReturns with E0423 and E0340");
    }
    expectCode("guarded arm body without return still needs E0340", prelude + R"(
private i32 Pick(Color c) {
    match (c) {
        Color.Red if Flag() => { i32 n = 1; }
        Color.Red => return 2;
        Color.Green => return 3;
        Color.Blue => return 4;
    }
}
public i32 Main() => Pick(Color.Red);
)", "E0340");
}

} // namespace

int main() {
    testParserAst();
    testParserGuardErrors();
    testSemaCoverageAndTypes();
    if (failures != 0) {
        std::cerr << failures << " match guard unit check(s) failed\n";
        return 1;
    }
    return 0;
}
