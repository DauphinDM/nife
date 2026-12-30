#include "frontend/generics.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "frontend/sema.h"
#include "support/diagnostics.h"

#include <initializer_list>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>

using namespace nife;

namespace {

int failures = 0;

bool check(bool ok, std::string_view label) {
    if (!ok) {
        std::cerr << "FAIL: " << label << '\n';
        ++failures;
    }
    return ok;
}

Program parse(const std::string& source, Diagnostics& diags) {
    Lexer lexer(source, diags);
    Parser parser(lexer.lex(), diags);
    return parser.parse();
}

Program analyzeFiles(std::initializer_list<std::string> files, std::string_view expected = {}) {
    Diagnostics diags;
    Program program;
    for (const auto& source : files) {
        auto part = parse(source, diags);
        for (auto& def : part.structs) program.structs.push_back(std::move(def));
        for (auto& def : part.enums) program.enums.push_back(std::move(def));
        for (auto& fn : part.functions) program.functions.push_back(std::move(fn));
        for (auto& def : part.interfaces) program.interfaces.push_back(std::move(def));
        for (auto& def : part.impls) program.impls.push_back(std::move(def));
        for (auto& def : part.structTemplates) program.structTemplates.push_back(std::move(def));
        for (auto& def : part.enumTemplates) program.enumTemplates.push_back(std::move(def));
        for (auto& fn : part.functionTemplates) program.functionTemplates.push_back(std::move(fn));
        for (auto& c : part.constants) program.constants.push_back(std::move(c));
    }
    if (!diags.hasErrors()) {
        Sema sema(program, diags, false);
        sema.analyze();
    }
    bool ok = expected.empty() && !diags.hasErrors();
    for (const auto& d : diags.items()) {
        if (!expected.empty() && d.code == expected) ok = true;
    }
    if (!check(ok, expected.empty() ? "expected clean analysis" : expected)) {
        for (const auto& source : files) std::cerr << source << '\n';
        for (const auto& d : diags.items()) std::cerr << d.code << ": " << d.message << '\n';
        return {};
    }
    return program;
}

const Function* freeFunction(const Program& program, std::string_view name) {
    for (const auto& fn : program.functions) {
        if (fn && !fn->isMethod && fn->name == name) return fn.get();
    }
    return nullptr;
}

Program analyzeSource(const std::string& source, Diagnostics& diags) {
    Program program = parse(source, diags);
    if (!diags.hasErrors()) {
        Sema sema(program, diags, false);
        sema.analyze();
    }
    return program;
}

void analyzeSources(std::initializer_list<std::string> files, Diagnostics& diags) {
    Program program;
    for (const auto& source : files) {
        auto part = parse(source, diags);
        for (auto& def : part.structs) program.structs.push_back(std::move(def));
        for (auto& def : part.enums) program.enums.push_back(std::move(def));
        for (auto& fn : part.functions) program.functions.push_back(std::move(fn));
        for (auto& def : part.interfaces) program.interfaces.push_back(std::move(def));
        for (auto& def : part.impls) program.impls.push_back(std::move(def));
        for (auto& def : part.structTemplates) program.structTemplates.push_back(std::move(def));
        for (auto& def : part.enumTemplates) program.enumTemplates.push_back(std::move(def));
        for (auto& fn : part.functionTemplates) program.functionTemplates.push_back(std::move(fn));
        for (auto& c : part.constants) program.constants.push_back(std::move(c));
    }
    if (!diags.hasErrors()) {
        Sema sema(program, diags, false);
        sema.analyze();
    }
}

bool hasExactDiagnostic(const Diagnostics& diags, std::string_view code,
                        std::string_view message) {
    for (const auto& d : diags.items()) {
        if (d.code == code && d.message == message) return true;
    }
    return false;
}

bool hasCode(const Diagnostics& diags, std::string_view code) {
    for (const auto& d : diags.items()) {
        if (d.code == code) return true;
    }
    return false;
}

int countCode(const std::string& source, std::string_view code) {
    Diagnostics diags;
    Program program = parse(source, diags);
    if (!diags.hasErrors()) {
        Sema sema(program, diags, false);
        sema.analyze();
    }
    int count = 0;
    for (const auto& diagnostic : diags.items()) {
        if (diagnostic.code == code) ++count;
    }
    return count;
}

void testClone() {
    Diagnostics diags;
    auto program = parse(R"(
        namespace Clone;
        public struct Box<T> { public T Value; public T Other; }
        public enum Wrap<T> { A(Box<T>), B(Box<T>) }
        public T Get<T>(Wrap<T> w) {
            match (w) {
                Wrap.A(Box { Value: x: T, Other: _: T }) | Wrap.B(Box { Value: x }) => return x;
            }
        }
    )", diags);
    if (!check(!diags.hasErrors() && program.functionTemplates.size() == 1, "parse generic match")) return;
    auto& fn = *program.functionTemplates.front();
    auto& root = fn.body->stmts.at(0)->arms.at(0).patterns.at(0);
    if (!check(root.kind == Pattern::Kind::Or && root.alternatives.size() == 2, "or root")) return;
    auto& path = *root.alternatives.front();
    auto& box = *path.subpatterns.at(0);
    auto& x = *box.fields.at(0).pattern;
    check(path.kind == Pattern::Kind::Path && path.path == "Wrap.A", "enum path");
    check(box.kind == Pattern::Kind::Struct && box.fields.size() == 2, "nested struct");
    check(x.kind == Pattern::Kind::Binding && x.name == "x" && x.hasTypeAscription &&
          x.ascriptionType.kind == Type::Kind::TypeParam, "typed binding");
    check(box.fields.at(1).pattern->kind == Pattern::Kind::Wildcard, "nested wildcard");
    path.enumId = 3;
    box.structId = 4;
    box.fields.front().fieldIndex = 0;
    x.bindingSlot = 5;
    x.resolvedType = Type::I64;
    auto clone = cloneFunctionTemplateForInstance(fn, {{"T", Type::I32}}, 0, {Type::I32}, "Get32", -1);
    const auto& copy = clone->body->stmts.at(0)->arms.at(0).patterns.at(0);
    const auto& a = *copy.alternatives.at(0);
    const auto& b = *a.subpatterns.at(0);
    const auto& value = *b.fields.at(0).pattern;
    check(copy.alternatives.at(1)->path == "Wrap.B" && &value != &x, "deep clone alternatives");
    check(value.ascriptionType == Type::I32 && b.fields.at(1).pattern->ascriptionType == Type::I32 &&
          x.ascriptionType.kind == Type::Kind::TypeParam, "substitute only in clone");
    check(a.enumId == -1 && b.structId == -1 && b.fields.front().fieldIndex == -1 &&
          value.bindingSlot == -1 && value.resolvedType == Type::Error, "reset clone resolution");
}

void testMutableClone() {
    Diagnostics diags;
    auto program = parse(R"(
        namespace CloneMut;
        public enum Pick<T> { Left(T), Right(T) }
        public T Choose<T>(Pick<T> p) {
            match (p) {
                Pick.Left(mut x: T) | Pick.Right(mut x) => return x;
            }
        }
    )", diags);
    if (!check(!diags.hasErrors() && program.functionTemplates.size() == 1,
               "parse generic mutable match")) return;
    auto& fn = *program.functionTemplates.front();
    auto& root = fn.body->stmts.at(0)->arms.at(0).patterns.at(0);
    if (!check(root.kind == Pattern::Kind::Or && root.alternatives.size() == 2,
               "mutable or root")) return;
    auto& left = *root.alternatives.at(0);
    auto& right = *root.alternatives.at(1);
    if (!check(left.kind == Pattern::Kind::Path && left.bindings.size() == 1 &&
                   left.subpatterns.size() == 1 && right.bindings.size() == 1 &&
                   right.subpatterns.size() == 1,
               "mutable alternatives shape")) return;
    check(left.bindings.at(0).isMutable && left.subpatterns.at(0)->isMutable &&
              right.bindings.at(0).isMutable && right.subpatterns.at(0)->isMutable,
          "mutable parsed in pattern and binding metadata");
    check(left.bindings.at(0).hasTypeAscription &&
              left.bindings.at(0).ascriptionType.kind == Type::Kind::TypeParam &&
              left.subpatterns.at(0)->hasTypeAscription &&
              left.subpatterns.at(0)->ascriptionType.kind == Type::Kind::TypeParam,
          "mutable typed binding ascription parsed");
    left.enumId = 3;
    left.bindings.at(0).slot = 5;
    left.subpatterns.at(0)->bindingSlot = 5;
    left.subpatterns.at(0)->resolvedType = Type::I64;
    auto clone = cloneFunctionTemplateForInstance(fn, {{"T", Type::I32}}, 0, {Type::I32},
                                                  "Choose32", -1);
    if (!check(clone && clone->body && clone->body->stmts.size() == 1,
               "clone generic mutable match")) return;
    const auto& copyRoot = clone->body->stmts.at(0)->arms.at(0).patterns.at(0);
    if (!check(copyRoot.kind == Pattern::Kind::Or && copyRoot.alternatives.size() == 2,
               "cloned mutable or root")) return;
    const auto& copyLeft = *copyRoot.alternatives.at(0);
    const auto& copyRight = *copyRoot.alternatives.at(1);
    check(copyLeft.kind == Pattern::Kind::Path && copyLeft.bindings.size() == 1 &&
              copyLeft.subpatterns.size() == 1 && copyRight.bindings.size() == 1 &&
              copyRight.subpatterns.size() == 1,
          "cloned mutable alternatives shape");
    check(copyLeft.bindings.at(0).isMutable && copyLeft.subpatterns.at(0)->isMutable &&
              copyRight.bindings.at(0).isMutable && copyRight.subpatterns.at(0)->isMutable,
          "clone preserves mutable pattern and binding metadata");
    check(copyLeft.bindings.at(0).ascriptionType == Type::I32 &&
              copyLeft.subpatterns.at(0)->ascriptionType == Type::I32,
          "clone substitutes mutable typed binding ascription");
    check(copyLeft.enumId == -1 && copyLeft.bindings.at(0).slot == -1 &&
              copyLeft.subpatterns.at(0)->bindingSlot == -1 &&
              copyLeft.subpatterns.at(0)->resolvedType == Type::Error,
          "clone resets mutable pattern resolution");
}

void testSlots() {
    auto program = analyzeFiles({R"(
        namespace Slots;
        public struct Pair { public i32 X; public i32 Y; }
        public enum E { A(Pair) = 7, B(i32, i32), C(i32, i32) }
        public i32 F(E e) {
            return match (e) {
                E.A(Pair { Y, X }) | E.B(X, Y), E.C(Y, X) if X > Y => X,
                _ => 0
            };
        }
        public i32 Main() => 0;
    )"});
    if (program.functions.empty()) return;
    const auto& expr = *program.functions.front()->body->stmts.at(0)->expr;
    const auto& arm = expr.matchArms.at(0);
    const auto& either = arm.patterns.at(0);
    const auto& a = *either.alternatives.at(0);
    const auto& b = *either.alternatives.at(1);
    const auto& c = arm.patterns.at(1);
    const auto& pair = *a.subpatterns.at(0);
    check(a.enumId == 0 && a.variant == 0 && a.discriminant == 7 &&
          a.resolvedType.kind == Type::Kind::PayloadEnum, "resolved enum");
    check(pair.structId == 0 && pair.resolvedType.kind == Type::Kind::Struct &&
          pair.fields.at(0).fieldIndex == 1 && pair.fields.at(1).fieldIndex == 0, "field order");
    const int x = pair.fields.at(1).pattern->bindingSlot;
    const int y = pair.fields.at(0).pattern->bindingSlot;
    check(pair.fields.front().shorthand && pair.fields.front().pattern->resolvedType == Type::I32 &&
          x >= 0 && y >= 0 && x != y, "distinct shorthand bindings");
    check(b.subpatterns.at(0)->bindingSlot == x && b.subpatterns.at(1)->bindingSlot == y &&
          c.subpatterns.at(0)->bindingSlot == y && c.subpatterns.at(1)->bindingSlot == x,
          "or and comma alternatives share slots by name");
    check(arm.guard && arm.guard->a->symbol == x && arm.guard->b->symbol == y &&
          arm.body->symbol == x, "guard and body read shared slots");
    check(expr.exhaustive && expr.matchArms.at(1).patterns.at(0).bindingSlot == -1,
          "wildcard covers without binding");
}

void testMutable() {
    const std::string clean = R"(
        namespace Mut;
        using std;
        public enum Inner { One(i32), Two(i32) }
        public enum Wrap { A(Inner), B(i32), C(i32), Empty }
        public enum Result { Ok(i32, str), Err(i32), None }
        public enum Pick { Left(i32), Right(i32) }
        public struct Point { public i32 X; public i32 Y; }
        public enum BoxPoint { P(Point), Empty }
        private i32 Bump(ref i32 x) { x += 1; return x; }
        private i32 Positional(Result r) {
            match (r) {
                Result.Ok(mut x, s) => { x += 1; x = x * 2; return x + Str.Length(s); }
                Result.Err(mut x) => { x = x - 3; return x; }
                Result.None => { return -1; }
            }
            return 0;
        }
        private i32 Nested(Wrap w) {
            match (w) {
                Wrap.A(Inner.One(mut x)) => { x += 10; return x; }
                Wrap.A(Inner.Two(mut x)) => { x += 20; return x; }
                Wrap.B(mut x) | Wrap.C(mut x) => { x += 30; return x; }
                else => { return -1; }
            }
            return 0;
        }
        private i64 Typed(Result r) {
            match (r) {
                Result.Ok(mut x: i32, s) => { x += Str.Length(s); return x as i64; }
                Result.Err(mut x: i32) => { return x as i64; }
                Result.None => { return -1; }
            }
            return 0;
        }
        private i32 Scalar(i32 n) {
            match (n) {
                mut x => { x += 5; return x; }
            }
            return 0;
        }
        private i32 StructShorthand(Point p) {
            match (p) {
                Point { mut X, Y } => { X += Y; return X; }
            }
            return 0;
        }
        private i32 StructColon(Point p) {
            match (p) {
                Point { X: mut x, Y: y } => { x = x + y; return x; }
            }
            return 0;
        }
        private i32 MatchExpr(Result r) => match (r) {
            Result.Ok(mut x, s) if (x += 1) > 1 => x,
            Result.Ok(mut x, s) => x + 100,
            Result.Err(mut x) => Bump(ref x),
            Result.None => -1,
        };
        private i32 CommaSame(Pick p) => match (p) {
            Pick.Left(mut x), Pick.Right(mut x) => x,
        };
        private i32 RefBorrow(Result r) {
            match (r) {
                Result.Ok(mut x, s) => { Bump(ref x); return x + Str.Length(s); }
                Result.Err(mut x) => { return Bump(ref x); }
                Result.None => { return -1; }
            }
            return 0;
        }
        private i32 StructView(BoxPoint box) {
            match (box) {
                BoxPoint.P(mut b) => {
                    ref Point pv = b;
                    pv.X += 1;
                    return pv.X + b.X;
                }
                BoxPoint.Empty => { return -1; }
            }
            return 0;
        }
        private i32 Shadow(i32 x, Result r) {
            mut i32 outer = 7;
            mut i32 result = 0;
            match (r) {
                Result.Ok(mut x, s) => { x += Str.Length(s); outer += 1; result = x; }
                Result.Err(mut x) => { x += outer; result = x; }
                Result.None => { result = 0; }
            }
            return result + x + outer;
        }
        public i32 Main() => 0;
    )";
    Program program = analyzeFiles({clean});
    if (!check(freeFunction(program, "Positional") != nullptr, "mutable clean program analyzed")) return;

    const Function* positional = freeFunction(program, "Positional");
    if (positional && positional->body && !positional->body->stmts.empty()) {
        const Stmt* match = positional->body->stmts.at(0).get();
        if (check(match && match->kind == Stmt::Kind::Match && match->arms.size() == 3,
                  "positional mut match shape")) {
            const MatchArm& okArm = match->arms.at(0);
            if (check(okArm.patterns.size() == 1 && okArm.patterns[0].subpatterns.size() == 2 &&
                          okArm.patterns[0].bindings.size() == 2,
                      "positional mut Ok pattern shape")) {
                const Pattern& x = *okArm.patterns[0].subpatterns.at(0);
                check(x.kind == Pattern::Kind::Binding && x.name == "x" && x.isMutable,
                      "positional payload mut binding isMutable");
                check(okArm.patterns[0].bindings.at(0).isMutable &&
                          !okArm.patterns[0].bindings.at(1).isMutable &&
                          !okArm.patterns[0].subpatterns.at(1)->isMutable,
                      "positional payload flat mutability metadata");
                check(x.bindingSlot >= 0 && x.bindingSlot == okArm.patterns[0].bindings.at(0).slot,
                      "positional payload mut binding slot");
                const Stmt* body = okArm.body.get();
                if (check(body && body->kind == Stmt::Kind::Block && body->stmts.size() >= 2,
                          "positional mut arm body shape")) {
                    const Stmt* add = body->stmts.at(0).get();
                    const Stmt* assign = body->stmts.at(1).get();
                    check(add && add->kind == Stmt::Kind::ExprStmt && add->expr &&
                              add->expr->kind == Expr::Kind::Assign &&
                              add->expr->op == TokenKind::PlusEq && add->expr->a &&
                              add->expr->a->kind == Expr::Kind::Var &&
                              add->expr->a->symbol == x.bindingSlot,
                          "compound assignment resolves mutable binding slot");
                    check(assign && assign->kind == Stmt::Kind::ExprStmt && assign->expr &&
                              assign->expr->kind == Expr::Kind::Assign &&
                              assign->expr->op == TokenKind::Eq && assign->expr->a &&
                              assign->expr->a->kind == Expr::Kind::Var &&
                              assign->expr->a->symbol == x.bindingSlot,
                          "assignment resolves mutable binding slot");
                }
            }
        }
    }

    const Function* nested = freeFunction(program, "Nested");
    if (nested && nested->body && !nested->body->stmts.empty()) {
        const Stmt* match = nested->body->stmts.at(0).get();
        if (check(match && match->kind == Stmt::Kind::Match && match->arms.size() == 4,
                  "nested mut match shape")) {
            const Pattern& first = match->arms.at(0).patterns.at(0);
            if (check(first.subpatterns.size() == 1 &&
                          first.subpatterns.at(0)->subpatterns.size() == 1,
                      "nested mut path shape")) {
                check(first.subpatterns.at(0)->subpatterns.at(0)->isMutable,
                      "nested enum payload mut binding isMutable");
            }
            const Pattern& either = match->arms.at(2).patterns.at(0);
            if (check(either.kind == Pattern::Kind::Or && either.alternatives.size() == 2,
                      "same-mutability or alternative shape")) {
                const Pattern& left = *either.alternatives.at(0);
                const Pattern& right = *either.alternatives.at(1);
                if (check(left.subpatterns.size() == 1 && right.subpatterns.size() == 1,
                          "same-mutability alternative bindings")) {
                    check(left.subpatterns.at(0)->isMutable && right.subpatterns.at(0)->isMutable,
                          "same-mutability alternatives stay mutable");
                    check(left.subpatterns.at(0)->bindingSlot >= 0 &&
                              left.subpatterns.at(0)->bindingSlot ==
                                  right.subpatterns.at(0)->bindingSlot,
                          "same-mutability alternatives share slot");
                }
            }
        }
    }

    const Function* typed = freeFunction(program, "Typed");
    if (typed && typed->body && !typed->body->stmts.empty()) {
        const Stmt* match = typed->body->stmts.at(0).get();
        if (check(match && match->kind == Stmt::Kind::Match && !match->arms.empty(),
                  "typed mut match shape")) {
            const Pattern& ok = match->arms.at(0).patterns.at(0);
            if (check(ok.subpatterns.size() == 2 && ok.bindings.size() == 2 &&
                          ok.subpatterns.at(0)->kind == Pattern::Kind::Binding,
                      "typed mut binding shape")) {
                const Pattern& x = *ok.subpatterns.at(0);
                check(x.name == "x" && x.isMutable && x.hasTypeAscription &&
                          x.ascriptionType == Type::I32 && ok.bindings.at(0).isMutable &&
                          ok.bindings.at(0).hasTypeAscription &&
                          ok.bindings.at(0).ascriptionType == Type::I32,
                      "typed mut binding metadata");
            }
        }
    }

    const Function* scalar = freeFunction(program, "Scalar");
    if (scalar && scalar->body && !scalar->body->stmts.empty()) {
        const Stmt* match = scalar->body->stmts.at(0).get();
        if (check(match && match->kind == Stmt::Kind::Match && match->arms.size() == 1 &&
                      match->arms.at(0).patterns.size() == 1,
                  "scalar mut match shape")) {
            const Pattern& x = match->arms.at(0).patterns.at(0);
            check(x.kind == Pattern::Kind::Binding && x.name == "x" && x.isMutable &&
                      x.bindingSlot >= 0,
                  "scalar mut binding metadata");
        }
    }

    const Function* shorthand = freeFunction(program, "StructShorthand");
    if (shorthand && shorthand->body && !shorthand->body->stmts.empty()) {
        const Stmt* match = shorthand->body->stmts.at(0).get();
        if (check(match && match->kind == Stmt::Kind::Match && !match->arms.empty() &&
                      match->arms.at(0).patterns.at(0).fields.size() == 2,
                  "struct shorthand mut shape")) {
            const Pattern& point = match->arms.at(0).patterns.at(0);
            const PatternField& mx = point.fields.at(0);
            const PatternField& y = point.fields.at(1);
            check(mx.name == "X" && mx.shorthand && mx.pattern &&
                      mx.pattern->kind == Pattern::Kind::Binding && mx.pattern->isMutable,
                  "struct shorthand mut field isMutable");
            check(y.name == "Y" && y.shorthand && y.pattern && !y.pattern->isMutable,
                  "struct shorthand non-mut field immutable");
        }
    }

    const Function* colon = freeFunction(program, "StructColon");
    if (colon && colon->body && !colon->body->stmts.empty()) {
        const Stmt* match = colon->body->stmts.at(0).get();
        if (check(match && match->kind == Stmt::Kind::Match && !match->arms.empty() &&
                      match->arms.at(0).patterns.at(0).fields.size() == 2,
                  "struct colon mut shape")) {
            const Pattern& point = match->arms.at(0).patterns.at(0);
            const PatternField& mx = point.fields.at(0);
            const PatternField& y = point.fields.at(1);
            check(mx.name == "X" && !mx.shorthand && mx.pattern &&
                      mx.pattern->kind == Pattern::Kind::Binding &&
                      mx.pattern->name == "x" && mx.pattern->isMutable,
                  "struct colon mut field isMutable");
            check(y.name == "Y" && !y.shorthand && y.pattern && !y.pattern->isMutable,
                  "struct colon non-mut field immutable");
        }
    }

    const Function* matchExpr = freeFunction(program, "MatchExpr");
    if (matchExpr && matchExpr->body && !matchExpr->body->stmts.empty()) {
        const Stmt* ret = matchExpr->body->stmts.at(0).get();
        if (check(ret && ret->kind == Stmt::Kind::Return && ret->expr &&
                      ret->expr->kind == Expr::Kind::Match && !ret->expr->matchArms.empty(),
                  "match expression mut shape")) {
            const MatchExprArm& ok = ret->expr->matchArms.at(0);
            if (check(ok.patterns.size() == 1 && ok.patterns.at(0).subpatterns.size() == 2,
                      "match expression mut pattern shape")) {
                const Pattern& x = *ok.patterns.at(0).subpatterns.at(0);
                check(x.isMutable && x.bindingSlot >= 0, "match expression mut binding metadata");
                check(ok.guard && ok.guard->kind == Expr::Kind::Binary &&
                          ok.guard->op == TokenKind::Gt && ok.guard->a &&
                          ok.guard->a->kind == Expr::Kind::Assign &&
                          ok.guard->a->op == TokenKind::PlusEq && ok.guard->a->a &&
                          ok.guard->a->a->kind == Expr::Kind::Var &&
                          ok.guard->a->a->symbol == x.bindingSlot,
                      "guard assignment targets mutable binding slot");
                check(ok.body && ok.body->kind == Expr::Kind::Var &&
                          ok.body->symbol == x.bindingSlot,
                      "guard body reads mutated binding slot");
            }
        }
    }

    const Function* comma = freeFunction(program, "CommaSame");
    if (comma && comma->body && !comma->body->stmts.empty()) {
        const Stmt* ret = comma->body->stmts.at(0).get();
        if (check(ret && ret->kind == Stmt::Kind::Return && ret->expr &&
                      ret->expr->kind == Expr::Kind::Match && !ret->expr->matchArms.empty(),
                  "comma same-mutability match shape")) {
            const MatchExprArm& arm = ret->expr->matchArms.at(0);
            if (check(arm.patterns.size() == 2, "comma same-mutability pattern count")) {
                const Pattern& left = arm.patterns.at(0);
                const Pattern& right = arm.patterns.at(1);
                if (check(left.subpatterns.size() == 1 && right.subpatterns.size() == 1,
                          "comma same-mutability bindings")) {
                    check(left.subpatterns.at(0)->isMutable &&
                              right.subpatterns.at(0)->isMutable &&
                              left.subpatterns.at(0)->bindingSlot >= 0 &&
                              left.subpatterns.at(0)->bindingSlot ==
                                  right.subpatterns.at(0)->bindingSlot,
                          "comma same-mutability alternatives share mutable slot");
                }
            }
        }
    }

    const Function* refBorrow = freeFunction(program, "RefBorrow");
    if (refBorrow && refBorrow->body && !refBorrow->body->stmts.empty()) {
        const Stmt* match = refBorrow->body->stmts.at(0).get();
        if (check(match && match->kind == Stmt::Kind::Match && !match->arms.empty(),
                  "ref borrow mut match shape")) {
            const Pattern& ok = match->arms.at(0).patterns.at(0);
            const Stmt* body = match->arms.at(0).body.get();
            if (check(ok.subpatterns.size() == 2 && ok.subpatterns.at(0)->isMutable && body &&
                          body->kind == Stmt::Kind::Block && !body->stmts.empty(),
                      "ref borrow mut arm shape")) {
                const Stmt* callStmt = body->stmts.at(0).get();
                if (check(callStmt && callStmt->kind == Stmt::Kind::ExprStmt && callStmt->expr &&
                              callStmt->expr->kind == Expr::Kind::Call &&
                              callStmt->expr->args.size() == 1 && callStmt->expr->args.at(0),
                          "ref borrow helper call shape")) {
                    const Expr& arg = *callStmt->expr->args.at(0);
                    check(arg.kind == Expr::Kind::Var && arg.name == "x" &&
                              arg.symbol == ok.subpatterns.at(0)->bindingSlot &&
                              arg.mode == Mode::Ref,
                          "ref borrow resolves mutable binding as ref");
                }
            }
        }
    }

    const Function* structView = freeFunction(program, "StructView");
    if (structView && structView->body && !structView->body->stmts.empty()) {
        const Stmt* match = structView->body->stmts.at(0).get();
        if (check(match && match->kind == Stmt::Kind::Match && !match->arms.empty(),
                  "struct view mut match shape")) {
            const Pattern& holder = match->arms.at(0).patterns.at(0);
            const Stmt* body = match->arms.at(0).body.get();
            if (check(holder.subpatterns.size() == 1 && holder.subpatterns.at(0)->isMutable &&
                          body && body->kind == Stmt::Kind::Block && !body->stmts.empty(),
                      "struct view mut binding shape")) {
                const Stmt* view = body->stmts.at(0).get();
                const int bindingSlot = holder.subpatterns.at(0)->bindingSlot;
                check(view && view->kind == Stmt::Kind::ViewDecl && view->mode == Mode::Ref &&
                          view->name == "pv" && view->expr &&
                          view->expr->kind == Expr::Kind::Var && view->expr->name == "b" &&
                          view->expr->symbol == bindingSlot && bindingSlot >= 0,
                      "ref struct view roots at mutable binding");
            }
        }
    }

    const Function* shadow = freeFunction(program, "Shadow");
    if (shadow && shadow->body && shadow->params.size() == 2 && shadow->params.at(0).slot >= 0) {
        const Stmt* match = nullptr;
        for (const auto& stmt : shadow->body->stmts) {
            if (stmt && stmt->kind == Stmt::Kind::Match) {
                match = stmt.get();
                break;
            }
        }
        if (check(match && !match->arms.empty(), "shadow mut match shape")) {
            const Pattern& ok = match->arms.at(0).patterns.at(0);
            if (check(ok.subpatterns.size() == 2 && ok.subpatterns.at(0)->isMutable,
                      "shadow mut binding shape")) {
                check(ok.subpatterns.at(0)->bindingSlot >= 0 &&
                          ok.subpatterns.at(0)->bindingSlot != shadow->params.at(0).slot,
                      "shadow mut binding uses fresh slot");
            }
        }
    }

    analyzeFiles({R"(
        namespace MutGeneric;
        public enum Pick<T> { Left(T), Right(T) }
        private T Choose<T>(Pick<T> p, T replacement) {
            match (p) {
                Pick.Left(mut x: T) | Pick.Right(mut x) => { x = replacement; return x; }
            }
            return replacement;
        }
        public i32 Main() {
            Pick<i32> p = Pick::<i32>.Left(3);
            return Choose::<i32>(p, 4);
        }
    )"});

    const std::string bad =
        "namespace Bad; using std; "
        "public enum Result { Ok(i32, str), Err(i32), None } "
        "public enum Pick { Left(i32), Right(i32) } "
        "public struct Point { public i32 X; public i32 Y; } "
        "private i32 Bump(ref i32 x) => x; public i32 Main() => 0; ";
    analyzeFiles({bad + "private i32 F(Result r) => match (r) { Result.Ok(in x, s) => x, "
                        "Result.Err(e) => e, Result.None => 0 };"}, "E0431");
    analyzeFiles({bad + "private i32 F(Result r) => match (r) { Result.Ok(ref x, s) => x, "
                        "Result.Err(e) => e, Result.None => 0 };"}, "E0431");
    analyzeFiles({bad + "private i32 F(Result r) => match (r) { Result.Ok(mut _, s) => 1, "
                        "Result.Err(e) => e, Result.None => 0 };"}, "E0431");
    analyzeFiles({bad + "private i32 F(i32 n) => match (n) { mut _ => 0, _ => 1 };"}, "E0431");
    analyzeFiles({bad + "private i32 F(i32 n) => match (n) { mut 0 => 0, _ => 1 };"}, "E0431");
    analyzeFiles({bad + "private i32 F(Result r) => match (r) { mut Result.Ok(x, s) => x, "
                        "Result.Err(e) => e, Result.None => 0 };"}, "E0431");
    analyzeFiles({bad + "private i32 F(Point p) => match (p) { Point { mut _ } => 1 };"}, "E0431");
    analyzeFiles({bad + "private i32 F(Pick p) => match (p) { Pick.Left(mut x) | Pick.Right(x) => x };"},
                 "E0441");
    analyzeFiles({bad + "private i32 F(Pick p) => match (p) { Pick.Left(mut x), Pick.Right(x) => x };"},
                 "E0441");
    analyzeFiles({bad + "private i32 F(Pick p) => match (p) { Pick.Left(mut x), Pick.Right(mut x) => x };"});
    analyzeFiles({bad + "private i32 F(Result r) => match (r) { Result.Ok(mut x, x) => 1, "
                        "Result.Err(e) => e, Result.None => 0 };"}, "E0430");
    analyzeFiles({bad + "private i32 F(Result r) => match (r) { Result.Ok(x, s) => Bump(ref x), "
                        "Result.Err(e) => e, Result.None => 0 };"}, "E0362");
    analyzeFiles({bad + "private i32 F(Result r) { match (r) { Result.Ok(x, s) => { x = 1; return x; } "
                        "Result.Err(e) => { return e; } Result.None => { return 0; } } return 0; }"},
                 "E0320");

    const std::string viewHeader =
        "namespace ViewMut; using std; "
        "public struct Point { public i32 X; public i32 Y; } "
        "public enum Maybe { Some(Point), None } "
        "public i32 Main() => 0; ";
    analyzeFiles({viewHeader + R"(
        private i32 ReadIn(Maybe m) {
            match (m) {
                Maybe.Some(mut p) => { in Point pv = p; return pv.X; }
                Maybe.None => { return 0; }
            }
            return 0;
        }
        private i32 WriteRef(Maybe m) {
            match (m) {
                Maybe.Some(mut p) => { ref Point pv = p; pv.X += 1; return pv.X; }
                Maybe.None => { return 0; }
            }
            return 0;
        }
        private i32 ReleaseIn(Maybe m) {
            match (m) {
                Maybe.Some(mut p) => {
                    in Point pv = p;
                    i32 x = pv.X;
                    p = Point(3, 4);
                    return x + p.X;
                }
                Maybe.None => { return 0; }
            }
            return 0;
        }
        private i32 ReleaseRef(Maybe m) {
            match (m) {
                Maybe.Some(mut p) => {
                    ref Point pv = p;
                    pv.X += 1;
                    i32 x = pv.X;
                    p = Point(3, 4);
                    return x + p.X;
                }
                Maybe.None => { return 0; }
            }
            return 0;
        }
    )"});
    auto expectViewDiagnostic = [&](const std::string& label, const std::string& functions,
                                    std::string_view code, std::string_view message) {
        Diagnostics diags;
        analyzeSource(viewHeader + functions, diags);
        check(hasExactDiagnostic(diags, code, message), label);
    };
    expectViewDiagnostic(
        "mut binding in view field mutation exact E0605",
        "private i32 F(Maybe m) { match (m) { Maybe.Some(mut p) => { "
        "in Point pv = p; p.X = 3; return pv.X; } Maybe.None => { return 0; } } return 0; }",
        "E0605", "cannot mutate owner while a local view is live");
    expectViewDiagnostic(
        "mut binding in view reassignment exact E0603",
        "private i32 F(Maybe m) { match (m) { Maybe.Some(mut p) => { "
        "in Point pv = p; p = Point(3, 4); return pv.X; } Maybe.None => { return 0; } } return 0; }",
        "E0603", "owner 'p' cannot be reassigned while borrowed by a live view");
    expectViewDiagnostic(
        "mut binding ref view field mutation exact E0605",
        "private i32 F(Maybe m) { match (m) { Maybe.Some(mut p) => { "
        "ref Point pv = p; p.X = 3; return pv.X; } Maybe.None => { return 0; } } return 0; }",
        "E0605", "cannot mutate owner while a local view is live");
    expectViewDiagnostic(
        "mut binding in view call borrow exact E0605",
        "private i32 Touch(ref Point p) { p.X += 1; return p.X; } "
        "private i32 F(Maybe m) { match (m) { Maybe.Some(mut p) => { "
        "in Point pv = p; i32 x = Touch(ref p); return x + pv.X; } "
        "Maybe.None => { return 0; } } return 0; }",
        "E0605", "call borrow of 'p' conflicts with a live local view");
    expectViewDiagnostic(
        "immutable binding ref view exact E0362",
        "private i32 F(Maybe m) { match (m) { Maybe.Some(p) => { "
        "ref Point pv = p; return pv.X; } Maybe.None => { return 0; } } return 0; }",
        "E0362", "cannot create a 'ref' view from immutable owner 'p'");
    expectViewDiagnostic(
        "immutable binding in view field mutation exact E0320",
        "private i32 F(Maybe m) { match (m) { Maybe.Some(p) => { "
        "in Point pv = p; p.X = 3; return pv.X; } Maybe.None => { return 0; } } return 0; }",
        "E0320", "cannot assign to immutable variable 'p'; declare it 'mut'");
}

void testCoverage() {
    const std::string prefix =
        "namespace Match; public enum E { A(i32), B(i32), C(bool) } "
        "public struct S { public E Item; public i32 N; } "
        "public enum W { Some(S), None } public i32 Main() => 0; ";
    auto match = [&](const std::string& arms, std::string_view code = {}) {
        analyzeFiles({prefix + "private i32 F(W w) => match (w) { " + arms + " };"}, code);
    };
    match("W.Some(S { N }) => N, W.None => 0");
    match("W.Some(S { Item: E.A(x) | E.B(x) }) if x > 0 => x, _ => 0");
    match("W.Some(S { Item: E.A(_) }) => 1, W.None => 0", "E0423");
    match("W.Some(_) if true => 1, W.None => 0", "E0423");
    match("W.Some(S {}) => 1, W.Some(_) => 2, W.None => 0", "E0422");
    match("_ => 1, W.None => 0", "E0422");
    match("W.Some(S { Item: _ | E.A(_) }) => 1, W.None => 0", "E0422");
    match("W.Some(_ | S {}) => 1, W.None => 0", "E0422");
    match("W.Some(S { Item: E.A(_) | _ }) => 1, W.None => 0");
    match("W.Some(S { Item: E.A(_) | E.B(_) }) => 1, W.None => 0", "E0423");
    match("W.Some(S { N }) if N => N, _ => 0", "E0310");
    match("W.Some(S { N }) => N, W.None => N", "E0321");
    match("W.Some(S { Item: E.A(x), N: x }) => 1, _ => 0", "E0430");
    match("W.Some(S { Item: E.A(x) | E.B(y) }) => 1, _ => 0", "E0441");
    match("W.Some(S { Item: E.A(x) | E.C(x) }) => 1, _ => 0", "E0441");
    match("W.Some(S { N: _, N: _ }) => 1, _ => 0", "E0442");
    match("W.Some(S { Missing }) => 1, _ => 0", "E0442");
    match("W.Some(S { N: x: i64 }) => 1, _ => 0", "E0443");
    match("W.Some(_: E) => 1, _ => 0", "E0443");
    analyzeFiles({prefix + "private S F(S s) => match (s) { whole: S => whole };"});
    analyzeFiles({prefix + "private i32 F(S s) { match (s) { S { N } => return N; } }"});
    analyzeFiles({prefix + "private void F(S s) { match (s) { S { N } => { N = 1; } } }"}, "E0320");
    analyzeFiles({prefix + "private i32 F(S s) => match (s) { S { N } if N > 0 => N };"}, "E0423");

    // Precise nested exhaustiveness: finite enum/struct/bool constructor matrices.
    match("W.Some(S { Item: E.A(_) }) => 1, W.Some(S { Item: E.B(_) }) => 2, "
          "W.Some(S { Item: E.C(_) }) => 3, W.None => 0");
    match("W.Some(S { Item: E.A(_) }) => 1, W.Some(S { Item: E.B(_) }) => 2, W.None => 0", "E0423");
    match("W.Some(S { Item: E.C(true) | E.C(false) }) => 1, W.Some(S { Item: E.A(_) }) => 2, "
          "W.Some(S { Item: E.B(_) }) => 3, W.None => 0");
    match("W.Some(S { Item: E.A(_) | E.B(_) }) => 1, W.Some(S { Item: E.C(true) | E.C(false) }) => 2, "
          "W.None => 0");
    match("W.Some(S { Item: E.A(_) | E.B(_) | E.C(_) }) if true => 1, W.None => 0", "E0423");
    analyzeFiles({prefix + "private i32 G(S s) => match (s) { S { Item: E.A(_) | E.B(_) | E.C(_) } => 1 };"});
    analyzeFiles({prefix + "private i32 G(S s) => match (s) { S { Item: E.A(_) | E.B(_) } => 1 };"}, "E0423");
    const std::string boolPrefix =
        "namespace Product; public enum B { Pair(bool, bool), Idle } public i32 Main() => 0; ";
    auto boolMatch = [&](const std::string& arms, std::string_view code = {}) {
        analyzeFiles({boolPrefix + "private i32 F(B b) => match (b) { " + arms + " };"}, code);
    };
    boolMatch("B.Pair(true, _) => 1, B.Pair(false, true) => 2, B.Pair(false, false) => 3, B.Idle => 4");
    boolMatch("B.Pair(true, true) => 1, B.Pair(true, false) => 2, B.Pair(false, _) => 3, B.Idle => 4");
    boolMatch("B.Pair(true, _) => 1, B.Pair(false, true) => 2, B.Idle => 4", "E0423");
    boolMatch("B.Pair(true, _) if true => 1, B.Pair(false, true) => 2, B.Pair(false, false) => 3, "
              "B.Idle => 4", "E0423");
    const std::string scalarPrefix =
        "namespace NestedScalar; public struct S { public i32 N; } public i32 Main() => 0; ";
    analyzeFiles({scalarPrefix + "private i32 F(S s) => match (s) { S { N: 1 } => 1, S { N: 2 } => 2 };"},
                 "E0423");
    analyzeFiles({scalarPrefix + "private i32 F(S s) => match (s) { S { N: 1 } => 1, S { N } => 2 };"});

    // Integer scalar columns with remaining columns are partitioned into finite
    // representative cells over the full signed/unsigned ordered domain.
    const std::string intMatrixPrefix =
        "namespace IntMatrix; "
        "public struct IS { public i32 N; public bool B; } "
        "public struct I64S { public i64 N; public bool B; } "
        "public struct U32S { public u32 N; public bool B; } "
        "public struct U64S { public u64 N; public bool B; } "
        "public struct PairI { public i32 X; public i32 Y; } "
        "public enum IE { A(i32, bool), B } "
        "public i32 Main() => 0; ";
    auto intMatch = [&](const std::string& body, std::string_view code = {}) {
        analyzeFiles({intMatrixPrefix + body}, code);
    };
    intMatch("private i32 F(IS s) => match (s) { "
             "IS { N: ..=5, B: true } => 1, IS { N: 6.., B: true } => 2, "
             "IS { N: ..=5, B: false } => 3, IS { N: 6.., B: false } => 4 };");
    intMatch("private i32 F(IS s) => match (s) { "
             "IS { N: ..=5, B: true } => 1, IS { N: 6.., B: true } => 2, "
             "IS { N: ..=5, B: false } => 3 };",
             "E0423");
    intMatch("private i32 F(IS s) => match (s) { "
             "IS { N: 0..=5, B: true } => 1, IS { N: 6.., B: true } => 2, "
             "IS { N: 0..=5, B: false } => 3, IS { N: 6.., B: false } => 4 };",
             "E0423");
    intMatch("private bool Flag() => false; private i32 F(IS s) => match (s) { "
             "IS { N: ..=5, B: true } => 1, IS { N: 6.., B: true } if Flag() => 2, "
             "IS { N: ..=5, B: false } => 3, IS { N: 6.., B: false } => 4 };",
             "E0423");
    intMatch("private i32 F(IE e) => match (e) { "
             "IE.A(..=5, true) => 1, IE.A(6.., true) => 2, "
             "IE.A(..=5, false) => 3, IE.A(6.., false) => 4, IE.B => 5 };");
    intMatch("private i32 F(IE e) => match (e) { "
             "IE.A(..=5, true) => 1, IE.A(6.., true) => 2, "
             "IE.A(..=5, false) => 3, IE.B => 5 };",
             "E0423");
    intMatch("private i32 F(PairI p) => match (p) { "
             "PairI { X: ..=5, Y: ..=5 } => 1, PairI { X: 6.., Y: ..=5 } => 2, "
             "PairI { X: ..=5, Y: 6.. } => 3, PairI { X: 6.., Y: 6.. } => 4 };");
    intMatch("private i32 F(PairI p) => match (p) { "
             "PairI { X: ..=5, Y: ..=5 } => 1, PairI { X: 6.., Y: ..=5 } => 2, "
             "PairI { X: ..=5, Y: 6.. } => 3 };",
             "E0423");
    intMatch("private i32 F(IS s) => match (s) { "
             "IS { N: -2147483648, B: true } => 1, IS { N: -2147483647.., B: true } => 2, "
             "IS { N: -2147483648, B: false } => 3, IS { N: -2147483647.., B: false } => 4 };");
    intMatch("private i32 F(I64S s) => match (s) { "
             "I64S { N: -9223372036854775808, B: true } => 1, "
             "I64S { N: -9223372036854775807.., B: true } => 2, "
             "I64S { N: -9223372036854775808, B: false } => 3, "
             "I64S { N: -9223372036854775807.., B: false } => 4 };");
    intMatch("private i32 F(U32S s) => match (s) { "
             "U32S { N: 0..=4294967294, B: true } => 1, U32S { N: 4294967295.., B: true } => 2, "
             "U32S { N: 0..=4294967294, B: false } => 3, U32S { N: 4294967295.., B: false } => 4 };");
    intMatch("private i32 F(U64S s) => match (s) { "
             "U64S { N: 0..=18446744073709551614, B: true } => 1, "
             "U64S { N: 18446744073709551615.., B: true } => 2, "
             "U64S { N: 0..=18446744073709551614, B: false } => 3, "
             "U64S { N: 18446744073709551615.., B: false } => 4 };");
    intMatch("private i32 F(IS s) => match (s) { "
             "IS { N: ..=-1, B: true } => 1, IS { N: 0..100, B: true } => 2, "
             "IS { N: 100..=200, B: true } => 3, IS { N: 201.., B: true } => 4, "
             "IS { N: ..=-1, B: false } => 5, IS { N: 0..100, B: false } => 6, "
             "IS { N: 100..=200, B: false } => 7, IS { N: 201.., B: false } => 8 };");
    intMatch("private i32 F(IS s) => match (s) { "
             "IS { N: ..=-1 | 0..=100, B: true } => 1, IS { N: 101.., B: true } => 2, "
             "IS { N: ..=-1 | 0..=100, B: false } => 3, IS { N: 101.., B: false } => 4 };");
    intMatch("private i32 F(IS s) => match (s) { "
             "IS { N: 0..=5 | _, B: true } => 1, "
             "IS { N: ..=5, B: false } => 2, IS { N: 6.., B: false } => 3 };");
    // Open-start exclusive-empty ranges (`..0`, `..MIN`) are valid non-matching
    // rows: ignored for coverage/partition, never contributing a partition cell.
    intMatch("private i32 F(U32S s) => match (s) { "
             "U32S { N: ..=5, B: true } => 1, U32S { N: 6.., B: true } => 2, "
             "U32S { N: ..=5, B: false } => 3, U32S { N: 6.., B: false } => 4, "
             "U32S { N: ..0, B: false } => 5 };");
    intMatch("private i32 F(IS s) => match (s) { "
             "IS { N: ..=5, B: true } => 1, IS { N: 6.., B: true } => 2, "
             "IS { N: ..=5, B: false } => 3, IS { N: 6.., B: false } => 4, "
             "IS { N: ..-2147483648, B: false } => 5 };");
    intMatch("private i32 F(U32S s) => match (s) { "
             "U32S { N: ..0, B: true } => 1, U32S { N: ..0, B: false } => 2 };",
             "E0423");
    intMatch("private i32 F(IS s) => match (s) { "
             "IS { N: ..-2147483648, B: true } => 1, "
             "IS { N: ..-2147483648, B: false } => 2 };",
             "E0423");
    intMatch("private i32 F(U32S s) => match (s) { "
             "U32S { N: ..=5, B: true } => 1, U32S { N: 6.., B: true } => 2, "
             "U32S { N: ..=5, B: false } => 3, U32S { N: ..0, B: false } => 4 };",
             "E0423");
    intMatch("private i32 F(U32S s) => match (s) { "
             "U32S { N: ..0 | ..=5, B: true } => 1, U32S { N: 6.., B: true } => 2, "
             "U32S { N: ..=5, B: false } => 3, U32S { N: 6.., B: false } => 4 };");
    analyzeFiles(
        {"namespace EmptyRangeTop; private i32 F(u32 x) => match (x) { ..0 => 1 }; "
         "public i32 Main() => 0;"},
        "E0423");
    analyzeFiles(
        {"namespace EmptyRangeTopU; private i32 F(u32 x) => match (x) { ..0 => 1, 0.. => 2 }; "
         "public i32 Main() => 0;"});
    analyzeFiles(
        {"namespace EmptyRangeTopI; private i32 F(i32 x) => "
         "match (x) { ..-2147483648 => 1, -2147483648.. => 2 }; public i32 Main() => 0;"});
    const std::string strMatrixPrefix =
        "namespace IntMatrixStr; public struct StrS { public str T; public bool B; } "
        "public i32 Main() => 0; ";
    analyzeFiles({strMatrixPrefix + "private i32 F(StrS s) => match (s) { "
                                       "StrS { T: \"a\", B: true } => 1, StrS { T: \"b\", B: true } => 2, "
                                       "StrS { T: \"a\", B: false } => 3, StrS { T: \"b\", B: false } => 4 };"},
                 "E0423");
    const std::string floatMatrixPrefix =
        "namespace IntMatrixFloat; public struct FloatS { public f64 V; public bool B; } "
        "public i32 Main() => 0; ";
    analyzeFiles({floatMatrixPrefix + "private i32 F(FloatS s) => match (s) { "
                                       "FloatS { V: 1, B: true } => 1, FloatS { V: 2, B: true } => 2, "
                                       "FloatS { V: 1, B: false } => 3, FloatS { V: 2, B: false } => 4 };"},
                 "E0423");

    // Deep nested wildcard payloads must short-circuit instead of walking the
    // full 2^N constructor tree (regression for exponential matrix work).
    std::string deep = "namespace Deep; public enum E0 { A, B } ";
    for (int level = 1; level <= 24; ++level) {
        const std::string prev = "E" + std::to_string(level - 1);
        const std::string cur = "E" + std::to_string(level);
        deep += "public enum " + cur + " { A(" + prev + "), B(" + prev + ") } ";
    }
    deep += "private i32 F(E24 e) => match (e) { "
            "E24.A(E23.A(_) | E23.B(_)) | E24.B(E23.A(_) | E23.B(_)) => 1 }; "
            "public i32 Main() => 0;";
    analyzeFiles({deep});

    // Type-aware totality keeps independently covered products from branching
    // into exponential row counts.
    std::string wideBool = "namespace WideBool; public enum Both16 { Both(";
    for (int i = 0; i < 16; ++i) wideBool += (i ? ", bool" : "bool");
    wideBool += "), None } private i32 F(Both16 b) => match (b) { Both16.Both(";
    for (int i = 0; i < 16; ++i) wideBool += (i ? ", true | false" : "true | false");
    wideBool += ") => 1, Both16.None => 2 }; public i32 Main() => 0;";
    analyzeFiles({wideBool});
    std::string wideChain = "namespace WideChain; public enum W0 { A(bool), B(bool) } ";
    for (int level = 1; level <= 7; ++level) {
        const std::string prev = "W" + std::to_string(level - 1);
        const std::string cur = "W" + std::to_string(level);
        wideChain += "public enum " + cur + " { A(" + prev + ", bool), B(" + prev + ", bool) } ";
    }
    wideChain += "private i32 F(W7 e) => match (e) { W7.A(_, true | false) => 1, "
                 "W7.B(_, true | false) => 2 }; public i32 Main() => 0;";
    analyzeFiles({wideChain});

    // Precise nested reachability fallback (E0422) against preceding rows.
    match("W.Some(S { Item: E.A(_) }) => 1, W.Some(S { Item: E.A(_) }) => 2, "
          "W.Some(S { Item: E.B(_) }) => 3, W.Some(S { Item: E.C(_) }) => 4, W.None => 0", "E0422");
    match("W.Some(S { Item: E.A(_) }) => 1, W.Some(S { Item: E.B(_) }) => 2, "
          "W.Some(S { Item: E.C(_) }) => 3, W.None => 0");
    match("W.Some(S { Item: E.A(_) | E.B(_) }) => 1, W.Some(S { Item: E.A(_) }) => 2, "
          "W.Some(S { Item: E.C(_) }) => 3, W.None => 0", "E0422");
    match("W.Some(S { Item: E.A(_) }) => 1, W.Some(S { Item: E.B(_) }) => 2, "
          "W.Some(S { Item: E.C(_) }) => 3, W.None => 0, _ => 9", "E0422");
    match("W.Some(S { Item: E.A(_) }) if true => 1, W.Some(S { Item: E.A(_) }) => 2, "
          "W.Some(S { Item: E.B(_) }) => 3, W.Some(S { Item: E.C(_) }) => 4, W.None => 0");
    analyzeFiles({prefix + "private i32 G(S s) => match (s) { "
                          "S { Item: E.A(_) | E.B(_) | E.C(_), N: _ } => 1, S { N: 5 } => 2 };"},
                 "E0422");
    analyzeFiles({prefix + "private i32 G(S s) => match (s) { "
                          "S { Item: E.A(_) | E.B(_) | E.C(_), N: 0 } => 1, "
                          "S { Item: E.A(_), N: 5 } => 2, _ => 0 };"});
    analyzeFiles({scalarPrefix + "private i32 F(S s) => match (s) { "
                                 "S { N: 1 } => 1, S { N: 1 } => 2, S { N } => 3 };"},
                 "E0422");
    const std::string strNested =
        "namespace NestedStr; public struct S { public str Text; } public i32 Main() => 0; ";
    analyzeFiles({strNested + "private i32 F(S s) => match (s) { "
                              "S { Text: \"a\" } => 1, S { Text: \"a\" } => 2, S { Text } => 3 };"},
                 "E0422");
    analyzeFiles({strNested + "private i32 F(S s) => match (s) { "
                              "S { Text: \"a\" } => 1, S { Text: \"b\" } => 2, S { Text } => 3 };"});
    const std::string nestedBool =
        "namespace NestedBool; public struct S { public bool B; } public i32 Main() => 0; ";
    analyzeFiles({nestedBool + "private i32 F(S s) => match (s) { "
                                "S { B: true } => 1, S { B: true } => 2, S { B: false } => 3 };"},
                 "E0422");
    const std::string nestedWide =
        "namespace NestedWide; public struct S { public i64 X; } "
        "public struct U { public u64 X; } public i32 Main() => 0; ";
    analyzeFiles({nestedWide + "private i32 F(S s) => match (s) { "
                                "S { X: 4294967296 } => 1, S { X: 0 } => 2, S { X } => 3 };"});
    analyzeFiles({nestedWide + "private i32 F(U u) => match (u) { "
                                "U { X: 4294967296 } => 1, U { X: 0 } => 2, U { X } => 3 };"});
    analyzeFiles({nestedWide + "private i32 F(S s) => match (s) { "
                                "S { X: 4294967296 } => 1, S { X: 4294967296 } => 2, S { X } => 3 };"},
                 "E0422");
    const std::string nestedWideEnum =
        "namespace NestedWideEnum; public enum H { V(i64), N } public i32 Main() => 0; ";
    analyzeFiles({nestedWideEnum + "private i32 F(H h) => match (h) { "
                                    "H.V(4294967296) => 1, H.V(0) => 2, H.V(_) => 3, H.N => 4 };"});
    analyzeFiles({nestedWideEnum + "private i32 F(H h) => match (h) { "
                                    "H.V(4294967296) => 1, H.V(4294967296) => 2, H.N => 3 };"},
                 "E0422");

    // Nested integer range reachability: partition nested integer columns over
    // the union of earlier unguarded rows across all remaining columns.
    const std::string nestedRangePrefix =
        "namespace NestedRange; "
        "public enum E { A(i32), B } "
        "public struct S { public i32 N; public bool B; } "
        "public struct Pair { public i32 X; public i32 Y; } "
        "public struct S64 { public i64 N; } "
        "public struct U32S { public u32 N; } "
        "public struct U64S { public u64 N; } "
        "public i32 Main() => 0; ";
    const auto expectNestedRangeClean = [&](std::string_view label,
                                            const std::string& body) {
        Diagnostics diags;
        analyzeSource(nestedRangePrefix + body, diags);
        if (!check(!diags.hasErrors(), label)) {
            std::cerr << body << '\n';
            for (const auto& diagnostic : diags.items()) {
                std::cerr << diagnostic.code << ": " << diagnostic.message << '\n';
            }
        }
    };
    const auto expectNestedRangeUnreachable = [&](std::string_view label,
                                                  const std::string& body,
                                                  int expectedCount,
                                                  std::string_view expectedMessage) {
        Diagnostics diags;
        analyzeSource(nestedRangePrefix + body, diags);
        int count = 0;
        bool messagesOk = true;
        bool offsetsOrdered = true;
        std::size_t previousOffset = 0;
        for (const auto& diagnostic : diags.items()) {
            if (diagnostic.code != "E0422") continue;
            ++count;
            if (diagnostic.message != expectedMessage) messagesOk = false;
            if (count > 1 && diagnostic.loc.offset <= previousOffset) offsetsOrdered = false;
            previousOffset = diagnostic.loc.offset;
        }
        const bool ok = count == expectedCount && messagesOk && offsetsOrdered &&
                        diags.errorCount() == expectedCount;
        if (!check(ok, label)) {
            std::cerr << body << '\n';
            for (const auto& diagnostic : diags.items()) {
                std::cerr << diagnostic.code << ": " << diagnostic.message << '\n';
            }
        }
    };
    expectNestedRangeUnreachable(
        "nested covered literal after range",
        "private i32 F(E e) => match (e) { E.A(1..=5) => 1, E.A(2) => 2, E.B => 3, else => 0 };",
        1, "unreachable match pattern 'E.A'");
    expectNestedRangeUnreachable(
        "nested covered range after range",
        "private i32 F(E e) => match (e) { E.A(1..=5) => 1, E.A(2..=4) => 2, E.B => 3, else => 0 };",
        1, "unreachable match pattern 'E.A'");
    expectNestedRangeUnreachable(
        "nested covered range spans union of earlier rows",
        "private i32 F(S s) => match (s) { S { N: ..=5, B: true } => 1, "
        "S { N: 6..=10, B: true } => 2, S { N: 4..=7, B: true } => 3, _ => 0 };",
        1, "unreachable match pattern");
    expectNestedRangeUnreachable(
        "nested covered range spans adjacent earlier rows",
        "private i32 F(S s) => match (s) { S { N: 1..=2, B: true } => 1, "
        "S { N: 3..=4, B: true } => 2, S { N: 2..=3, B: true } => 3, _ => 0 };",
        1, "unreachable match pattern");
    expectNestedRangeClean(
        "nested partial overlap after literal stays reachable",
        "private i32 F(S s) => match (s) { S { N: 2, B: true } => 1, "
        "S { N: 1..=3, B: true } => 2, _ => 0 };");
    expectNestedRangeClean(
        "nested partial overlap between ranges stays reachable",
        "private i32 F(S s) => match (s) { S { N: 1..=3, B: true } => 1, "
        "S { N: 2..=5, B: true } => 2, _ => 0 };");
    expectNestedRangeClean(
        "nested open partial range overlap stays reachable",
        "private i32 F(E e) => match (e) { E.A(..=5) => 1, E.A(3..) => 2, E.B => 3, else => 0 };");
    expectNestedRangeClean(
        "nested multi-column missing bool cell stays reachable",
        "private i32 F(S s) => match (s) { S { N: 1..=5, B: true } => 1, "
        "S { N: 2..=4, B: false } => 2, _ => 0 };");
    expectNestedRangeUnreachable(
        "nested multi-column covered bool cells make range unreachable",
        "private i32 F(S s) => match (s) { S { N: 1..=5, B: true } => 1, "
        "S { N: 1..=5, B: false } => 2, S { N: 2..=4, B: false } => 3, _ => 0 };",
        1, "unreachable match pattern");
    expectNestedRangeUnreachable(
        "nested wildcard prior row covers integer range",
        "private i32 F(S s) => match (s) { S { N: _, B: true } => 1, "
        "S { N: 2..=4, B: true } => 2, _ => 0 };",
        1, "unreachable match pattern");
    expectNestedRangeUnreachable(
        "nested binding prior row covers integer range",
        "private i32 F(S s) => match (s) { S { N: x, B: true } => x, "
        "S { N: 2..=4, B: true } => 2, _ => 0 };",
        1, "unreachable match pattern");
    expectNestedRangeClean(
        "nested wildcard prior row does not cross bool cells",
        "private i32 F(S s) => match (s) { S { N: _, B: true } => 1, "
        "S { N: 2..=4, B: false } => 2, _ => 0 };");
    expectNestedRangeUnreachable(
        "nested multi-integer covered product",
        "private i32 F(Pair p) => match (p) { Pair { X: 1..=5, Y: 1..=5 } => 1, "
        "Pair { X: 2..=4, Y: 2..=4 } => 2, _ => 0 };",
        1, "unreachable match pattern");
    expectNestedRangeClean(
        "nested multi-integer partial product stays reachable",
        "private i32 F(Pair p) => match (p) { Pair { X: 1..=5, Y: 1..=5 } => 1, "
        "Pair { X: 2..=4, Y: 6 } => 2, _ => 0 };");
    expectNestedRangeUnreachable(
        "nested multi-integer union product covers query",
        "private i32 F(Pair p) => match (p) { Pair { X: 1..=2, Y: 1..=5 } => 1, "
        "Pair { X: 3..=4, Y: 1..=5 } => 2, Pair { X: 2..=3, Y: 2..=4 } => 3, _ => 0 };",
        1, "unreachable match pattern");
    expectNestedRangeUnreachable(
        "nested Or query covered by prior range",
        "private i32 F(S s) => match (s) { S { N: 1..=9, B: true } => 1, "
        "S { N: 1..=5 | 6..=9, B: true } => 2, _ => 0 };",
        1, "unreachable match pattern");
    expectNestedRangeUnreachable(
        "nested Or alternative covered by prior range",
        "private i32 F(E e) => match (e) { E.A(1..=5) => 1, E.A(1..=3 | 6..) => 2, "
        "E.B => 3, else => 0 };",
        1, "unreachable match pattern");
    expectNestedRangeUnreachable(
        "prior Or alternatives union covers nested range",
        "private i32 F(E e) => match (e) { E.A(1..=3 | 4..=5) => 1, E.A(2..=4) => 2, "
        "E.B => 3, else => 0 };",
        1, "unreachable match pattern 'E.A'");
    expectNestedRangeClean(
        "nested Or partial alternatives stay reachable",
        "private i32 F(S s) => match (s) { S { N: 1..=3, B: true } => 1, "
        "S { N: 2..=4 | 5..=6, B: true } => 2, _ => 0 };");
    expectNestedRangeUnreachable(
        "nested i32 min literal covered by open-start range",
        "private i32 F(E e) => match (e) { E.A(..=-2147483648) => 1, "
        "E.A(-2147483648) => 2, E.B => 3, else => 0 };",
        1, "unreachable match pattern 'E.A'");
    expectNestedRangeUnreachable(
        "nested i32 max literal covered by open range",
        "private i32 F(E e) => match (e) { E.A(-2147483648..) => 1, "
        "E.A(2147483647) => 2, E.B => 3, else => 0 };",
        1, "unreachable match pattern 'E.A'");
    expectNestedRangeUnreachable(
        "nested i64 min literal covered by open-start range",
        "private i32 F(S64 s) => match (s) { S64 { N: ..=-9223372036854775808 } => 1, "
        "S64 { N: -9223372036854775808 } => 2, _ => 0 };",
        1, "unreachable match pattern");
    expectNestedRangeUnreachable(
        "nested u32 max literal covered by open range",
        "private i32 F(U32S s) => match (s) { U32S { N: 4294967295.. } => 1, "
        "U32S { N: 4294967295 } => 2, _ => 0 };",
        1, "unreachable match pattern");
    expectNestedRangeUnreachable(
        "nested u64 max literal covered by open range",
        "private i32 F(U64S s) => match (s) { U64S { N: 18446744073709551615.. } => 1, "
        "U64S { N: 18446744073709551615 } => 2, _ => 0 };",
        1, "unreachable match pattern");
    expectNestedRangeUnreachable(
        "nested exclusive range covers literal",
        "private i32 F(S s) => match (s) { S { N: 0..5, B: true } => 1, "
        "S { N: 4, B: true } => 2, _ => 0 };",
        1, "unreachable match pattern");
    expectNestedRangeClean(
        "nested exclusive end literal stays reachable",
        "private i32 F(S s) => match (s) { S { N: 0..5, B: true } => 1, "
        "S { N: 5, B: true } => 2, _ => 0 };");
    expectNestedRangeUnreachable(
        "nested adjacent exclusive ranges cover query",
        "private i32 F(S s) => match (s) { S { N: ..=5, B: true } => 1, "
        "S { N: 6.., B: true } => 2, S { N: 3..=4, B: true } => 3, _ => 0 };",
        1, "unreachable match pattern");
    expectNestedRangeClean(
        "nested empty open-start prior range adds no coverage",
        "private i32 F(U32S s) => match (s) { U32S { N: ..0 } => 1, "
        "U32S { N: 0 } => 2, _ => 0 };");
    expectNestedRangeClean(
        "nested empty open-start query stays conservative after full coverage",
        "private i32 F(S s) => match (s) { S { N: ..=5, B: true } => 1, "
        "S { N: 6.., B: true } => 2, S { N: ..=5, B: false } => 3, "
        "S { N: 6.., B: false } => 4, S { N: ..-2147483648, B: false } => 5 };");
    expectNestedRangeUnreachable(
        "nested total full-domain range query after full partition",
        "private i32 F(S s) => match (s) { S { N: ..=5 } => 1, S { N: 6.. } => 2, "
        "S { N: -2147483648.. } => 3 };",
        1, "unreachable match pattern");
    expectNestedRangeUnreachable(
        "nested total full-domain grid query after full partition",
        "private i32 F(Pair p) => match (p) { Pair { X: ..=5, Y: ..=5 } => 1, "
        "Pair { X: 6.., Y: ..=5 } => 2, Pair { X: ..=5, Y: 6.. } => 3, "
        "Pair { X: 6.., Y: 6.. } => 4, "
        "Pair { X: -2147483648.., Y: -2147483648.. } => 5 };",
        1, "unreachable match pattern");
    expectNestedRangeUnreachable(
        "total nested bool Or query reports root once",
        "private i32 F(S s) => match (s) { S { N: ..=5, B: true } => 1, "
        "S { N: 6.., B: true } => 2, S { N: ..=5, B: false } => 3, "
        "S { N: 6.., B: false } => 4, "
        "S { N: -2147483648.., B: true | false } => 5 };",
        1, "unreachable match pattern");
    expectNestedRangeUnreachable(
        "total nested wildcard/bool Or query reports root once",
        "private i32 F(S s) => match (s) { S { N: ..=5, B: true } => 1, "
        "S { N: 6.., B: true } => 2, S { N: ..=5, B: false } => 3, "
        "S { N: 6.., B: false } => 4, "
        "S { N: _, B: true | false } => 5 };",
        1, "unreachable match pattern");
    expectNestedRangeClean(
        "nested guarded prior range does not cover",
        "private bool Flag() => false; "
        "private i32 F(E e) => match (e) { E.A(1..=5) if Flag() => 1, "
        "E.A(2..=4) => 2, E.B => 3, else => 0 };");
    expectNestedRangeClean(
        "nested guarded multi-column row does not cover",
        "private bool Flag() => false; "
        "private i32 F(S s) => match (s) { S { N: 1..=5, B: true } if Flag() => 1, "
        "S { N: 2..=4, B: true } => 2, _ => 0 };");
    {
        Diagnostics diags;
        analyzeSource(nestedRangePrefix +
                          "private i32 F(E e) => match (e) { E.A(1..=5) => 1, "
                          "E.A(2..=4, true) => 2, E.B => 3, else => 0 };",
                      diags);
        bool sawE0422 = false;
        for (const auto& diagnostic : diags.items()) {
            if (diagnostic.code == "E0422") sawE0422 = true;
        }
        check(diags.hasErrors() && !sawE0422,
              "nested malformed pattern does not emit range E0422");
    }
    {
        Diagnostics diags;
        analyzeSource(nestedRangePrefix +
                          "private i32 F(S64 s) => match (s) { "
                          "S64 { N: 0..=9223372036854775808 } => 1, _ => 0 };",
                      diags);
        bool sawE0422 = false;
        bool sawOverflow = false;
        for (const auto& diagnostic : diags.items()) {
            if (diagnostic.code == "E0422") sawE0422 = true;
            if (diagnostic.code == "E0302") sawOverflow = true;
        }
        check(sawOverflow && !sawE0422,
              "nested overflowing range does not emit E0422");
    }
    {
        std::string capBody = "private i32 F(S s) => match (s) {";
        for (int i = 0; i < 300; ++i) {
            capBody += "S { N: " + std::to_string(i) + ", B: true } => " +
                       std::to_string(i) + ",";
        }
        capBody += "S { N: 0..=299, B: true } => 999, _ => 0 };";
        Diagnostics diags;
        analyzeSource(nestedRangePrefix + capBody, diags);
        bool sawE0422 = false;
        for (const auto& diagnostic : diags.items()) {
            if (diagnostic.code == "E0422") sawE0422 = true;
        }
        check(!diags.hasErrors() && !sawE0422,
              "nested range cell cap falls back to useful");
    }
    {
        std::string workBody = "private i32 F(Pair p) => match (p) {";
        for (int x = 0; x < 150; ++x) {
            for (int y = 0; y < 10; ++y) {
                workBody += "Pair { X: " + std::to_string(x) + ", Y: " +
                            std::to_string(y) + " } => " +
                            std::to_string(x * 10 + y) + ",";
            }
        }
        workBody += "Pair { X: 0..=149, Y: 0..=9 } => 9999, _ => 0 };";
        Diagnostics diags;
        analyzeSource(nestedRangePrefix + workBody, diags);
        bool sawE0422 = false;
        for (const auto& diagnostic : diags.items()) {
            if (diagnostic.code == "E0422") sawE0422 = true;
        }
        check(!diags.hasErrors() && !sawE0422,
              "nested range work cap falls back to useful");
    }
    {
        Diagnostics diags;
        analyzeSource(nestedRangePrefix +
                          "private i32 F(E e) => match (e) { E.A(1..=5) => 1, "
                          "E.A(2) => 2, E.A(2..=4) => 3, E.B => 4, else => 0 };",
                      diags);
        int count = 0;
        bool messagesOk = true;
        bool offsetsOrdered = true;
        std::size_t previousOffset = 0;
        for (const auto& diagnostic : diags.items()) {
            if (diagnostic.code != "E0422") continue;
            ++count;
            if (diagnostic.message != "unreachable match pattern 'E.A'") messagesOk = false;
            if (count > 1 && diagnostic.loc.offset <= previousOffset) offsetsOrdered = false;
            previousOffset = diagnostic.loc.offset;
        }
        check(count == 2 && messagesOk && offsetsOrdered && diags.errorCount() == 2,
              "nested range diagnostics preserve count, message, order, no duplicates");
    }
    {
        Diagnostics diags;
        analyzeSource(nestedRangePrefix +
                          "private i32 F(E e) => match (e) { E.A(1..=9) => 1, "
                          "E.A(1..=5 | 2) => 2, E.B => 3, else => 0 };",
                      diags);
        int count = 0;
        bool messagesOk = true;
        for (const auto& diagnostic : diags.items()) {
            if (diagnostic.code != "E0422") continue;
            ++count;
            if (diagnostic.message != "unreachable match pattern 'E.A'") messagesOk = false;
        }
        check(count == 1 && messagesOk && diags.errorCount() == 1,
              "unreachable nested Or query reports one root E0422 without cascade");
    }

    // Or-pattern alternative reachability, including nested Or nodes.
    match("W.Some(S { Item: E.A(_) }) | W.Some(S { Item: E.A(_) }) => 1, "
          "W.Some(S { Item: E.B(_) }) => 2, W.Some(S { Item: E.C(_) }) => 3, W.None => 0",
          "E0422");
    match("W.Some(S { Item: E.A(_) }) | W.Some(S { Item: E.B(_) }) => 1, "
          "W.Some(S { Item: E.C(_) }) => 2, W.None => 0");
    match("W.Some(S { Item: E.A(_) | E.A(_) }) => 1, W.Some(S { Item: E.B(_) }) => 2, "
          "W.Some(S { Item: E.C(_) }) => 3, W.None => 0", "E0422");
    match("W.Some(S { Item: E.A(_) | E.B(_), N: _ }) => 1, W.Some(S { Item: E.C(_) }) => 2, "
          "W.None => 0");
    match("W.Some(S { Item: E.A(_) }) => 1, "
          "W.Some(S { Item: E.A(_) }) | W.Some(S { Item: E.B(_) }) => 2, "
          "W.Some(S { Item: E.C(_) }) => 3, W.None => 0", "E0422");
    match("W.Some(S { Item: E.A(_) }) if true => 1, "
          "W.Some(S { Item: E.A(_) }) | W.Some(S { Item: E.B(_) }) => 2, "
          "W.Some(S { Item: E.C(_) }) => 3, W.None => 0");
    match("W.Some(S { Item: E.A(_) | E.A(_), N: _ }) => 1, "
          "W.Some(S { Item: E.B(_) }) => 2, W.Some(S { Item: E.C(_) }) => 3, W.None => 0",
          "E0422");

    // Context-aware nested Or alternatives: preceding unguarded rows can subsume
    // nested alternatives, while shallow-diagnosed top-level duplicates do not
    // suppress independent nested diagnostics.
    match("W.Some(S { Item: E.A(_) }) => 1, "
          "W.Some(S { Item: E.A(_) | E.B(_) }) => 2, "
          "W.Some(S { Item: E.C(_) }) => 3, W.None => 0", "E0422");
    match("W.None | W.None | W.Some(S { Item: E.A(_) | E.A(_) }) => 1, "
          "W.Some(S { Item: E.B(_) }) => 2, W.Some(S { Item: E.C(_) }) => 3", "E0422");
    const std::string exactPrefix =
        "namespace Exact; public enum E { A(i32), B(i32), C(bool) } "
        "public struct S { public E Item; public i32 N; } "
        "public enum W { Some(S), None } public i32 Main() => 0; ";
    check(countCode(exactPrefix +
                        "private i32 F(W w) => match (w) { "
                        "W.Some(S { Item: E.A(_) | E.A(_) }) => 1, "
                        "W.Some(S { Item: E.B(_) }) => 2, W.Some(S { Item: E.C(_) }) => 3, "
                        "W.None => 0 };",
                    "E0422") == 1,
          "nested Or duplicate reports exactly one E0422");
    check(countCode(exactPrefix +
                        "private i32 F(W w) => match (w) { "
                        "W.None | W.None | W.Some(S { Item: E.A(_) | E.A(_) }) => 1, "
                        "W.Some(S { Item: E.B(_) }) => 2, W.Some(S { Item: E.C(_) }) => 3 };",
                    "E0422") == 2,
          "top-level and nested Or duplicates each report E0422");
    check(countCode(exactPrefix +
                        "private i32 F(W w) => match (w) { "
                        "W.Some(S { Item: E.A(_) | E.A(_), Missing: _ }) => 1, "
                        "W.Some(S { Item: E.B(_) }) => 2, W.None => 0 };",
                    "E0422") == 0,
          "malformed pattern skips Or reachability fallback");
    match("W.Some(S { Item: E.A(_) }), W.Some(S { Item: E.A(_) }) => 1, "
          "W.Some(S { Item: E.B(_) }) => 2, W.Some(S { Item: E.C(_) }) => 3, W.None => 0",
          "E0422");
    match("W.Some(S { Item: E.A(_) | E.A(_) }) if true => 1, "
          "W.Some(S { Item: E.B(_) }) => 2, W.Some(S { Item: E.C(_) }) => 3, W.None => 0",
          "E0422");
    match("W.Some(S { Item: E.C(true | true), N: _ }) => 1, W.Some(S { Item: E.A(_) }) => 2, "
          "W.Some(S { Item: E.B(_) }) => 3, W.None => 0", "E0422");
    analyzeFiles({scalarPrefix + "private i32 F(S s) => match (s) { "
                                 "S { N: 1 | 1 } => 1, S { N } => 2 };"}, "E0422");
    analyzeFiles({strNested + "private i32 F(S s) => match (s) { "
                              "S { Text: \"a\" | \"a\" } => 1, S { Text } => 2 };"}, "E0422");
    analyzeFiles({"namespace GenOr; public enum G<T> { V(T), N } "
                  "public i32 Main() => 0; "
                  "private i32 F(G<i32> g) => match (g) { "
                  "G.V(1 | 1) => 1, G.V(_) => 2, G.N => 3 };"}, "E0422");
    const std::string totalEnclose =
        "namespace TotalEnclose; public enum E { A, B } public struct S { public E Item; } "
        "public i32 Main() => 0; ";
    analyzeFiles({totalEnclose + "private i32 F(S s) => match (s) { "
                                  "S { Item: E.A } => 1, S { Item: E.A | E.B } => 2 };"},
                 "E0422");
    check(countCode(exactPrefix +
                        "private i32 F(W w) => match (w) { _ => 1, "
                        "W.Some(S { Item: E.A(_) | E.A(_) }) => 2 };",
                    "E0422") == 1,
          "unreachable enclosing pattern does not cascade nested Or diagnostics");
    check(countCode(exactPrefix +
                        "private i32 F(W w) => match (w) { W.None => 0, "
                        "W.None | W.Some(S { Item: E.A(_) | E.A(_) }) => 1, "
                        "W.Some(S { Item: E.B(_) }) => 2, W.Some(S { Item: E.C(_) }) => 3 };",
                    "E0422") == 2,
          "shallow Or sibling diagnostic does not suppress nested duplicate");
}

void testCoverageWitness() {
    const auto expectDiagnostic = [&](std::string_view label, const std::string& source,
                                      std::string_view code, std::string_view message) {
        Diagnostics diags;
        analyzeSource(source, diags);
        check(hasExactDiagnostic(diags, code, message), label);
    };
    const auto expectDiagnosticFiles = [&](std::string_view label,
                                           std::initializer_list<std::string> files,
                                           std::string_view code, std::string_view message) {
        Diagnostics diags;
        analyzeSources(files, diags);
        check(hasExactDiagnostic(diags, code, message), label);
    };
    const auto expectNoErrors = [&](std::string_view label, const std::string& source) {
        Diagnostics diags;
        analyzeSource(source, diags);
        check(!diags.hasErrors(), label);
    };

    expectDiagnostic(
        "nested enum witness names missing nested variant",
        R"(namespace WitnessEnum;
           public enum Color { Red, Green, Blue }
           public enum Paint { Solid(Color), Clear }
           private i32 Read(Paint p) => match (p) {
               Paint.Solid(Color.Red) => 1,
               Paint.Solid(Color.Green) => 2,
               Paint.Clear => 0,
           };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on enum 'Paint'; missing Solid (for example WitnessEnum.Paint.Solid(WitnessEnum.Color.Blue))");
    expectDiagnostic(
        "nested Or coverage witness names uncovered value",
        R"(namespace WitnessOr;
           public enum Color { Red, Green, Blue }
           public enum Paint { Solid(Color), Clear }
           private i32 Read(Paint p) => match (p) {
               Paint.Solid(Color.Red | Color.Green) => 1,
               Paint.Clear => 0,
           };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on enum 'Paint'; missing Solid (for example WitnessOr.Paint.Solid(WitnessOr.Color.Blue))");
    expectDiagnostic(
        "top-level missing variant list preserved with witness",
        R"(namespace WitnessTop;
           public enum Color { Red, Green, Blue }
           private i32 F(Color c) => match (c) { Color.Red => 0 };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on enum 'Color'; missing Green, Blue (for example WitnessTop.Color.Green)");
    expectDiagnostic(
        "guarded arm excluded from witness coverage",
        R"(namespace WitnessGuard;
           public enum Color { Red, Green, Blue }
           private bool Flag() => false;
           private i32 F(Color c) => match (c) {
               Color.Red if Flag() => 1,
               Color.Green => 2,
               Color.Blue => 3,
           };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on enum 'Color'; missing Red (for example WitnessGuard.Color.Red)");
    expectDiagnostic(
        "missing unit variant witness has no payload parens",
        R"(namespace WitnessUnit;
           public enum Color { Red, Green }
           public enum Paint { Solid(Color), Clear }
           private i32 F(Paint p) => match (p) { Paint.Solid(_) => 1 };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on enum 'Paint'; missing Clear (for example WitnessUnit.Paint.Clear)");
    expectDiagnostic(
        "missing bool payload false witness",
        R"(namespace WitnessBoolFalse;
           public enum B { Pair(bool, bool), Idle }
           private i32 F(B b) => match (b) {
               B.Pair(true, _) => 1,
               B.Pair(false, true) => 2,
               B.Idle => 3,
           };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on enum 'B'; missing Pair (for example WitnessBoolFalse.B.Pair(false, false))");
    expectDiagnostic(
        "missing bool payload true witness",
        R"(namespace WitnessBoolTrue;
           public enum B { Pair(bool, bool), Idle }
           private i32 F(B b) => match (b) {
               B.Pair(false, _) => 1,
               B.Idle => 2,
           };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on enum 'B'; missing Pair (for example WitnessBoolTrue.B.Pair(true, false))");
    expectDiagnostic(
        "nested struct field witness",
        R"(namespace WitnessStruct;
           public enum Color { Red, Green, Blue }
           public struct Spec { public Color C; public bool B; }
           private i32 F(Spec s) => match (s) {
               Spec { C: Color.Red, B: true } => 1,
               Spec { C: Color.Red, B: false } => 2,
               Spec { C: Color.Green, B: false } => 3,
               Spec { C: Color.Blue, B: false } => 4,
           };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on struct 'Spec' (for example WitnessStruct.Spec { C: WitnessStruct.Color.Green, B: true })");
    expectDiagnostic(
        "nested struct field witness inside enum payload",
        R"(namespace WitnessNestedStruct;
           public enum Color { Red, Green, Blue }
           public struct Spec { public Color C; public bool B; }
           public enum Wrap { Item(Spec), None }
           private i32 F(Wrap w) => match (w) {
               Wrap.Item(Spec { C: Color.Red, B: true }) => 1,
               Wrap.None => 0,
           };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on enum 'Wrap'; missing Item (for example WitnessNestedStruct.Wrap.Item(WitnessNestedStruct.Spec { C: WitnessNestedStruct.Color.Red, B: false }))");
    expectDiagnostic(
        "non-exhaustive scalar literal witness omitted",
        R"(namespace WitnessScalarLiteral;
           public enum E { A(i32), B }
           private i32 F(E e) => match (e) { E.A(1) => 1, E.A(2) => 2, E.B => 0 };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on enum 'E'; missing A");
    expectDiagnostic(
        "missing variant scalar payload witness uses integer placeholder",
        R"(namespace WitnessScalar;
           public enum E { A(i32), B }
           private i32 F(E e) => match (e) { E.B => 0 };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on enum 'E'; missing A (for example WitnessScalar.E.A(<i32>))");
    expectDiagnostic(
        "missing variant str payload witness uses str placeholder",
        R"(namespace WitnessStr;
           public enum E { A(str), B }
           private i32 F(E e) => match (e) { E.B => 0 };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on enum 'E'; missing A (for example WitnessStr.E.A(<str>))");
    expectDiagnostic(
        "struct scalar literal field witness omitted",
        R"(namespace WitnessStructScalarLiteral;
           public struct S { public i32 N; }
           private i32 F(S s) => match (s) { S { N: 1 } => 1, S { N: 2 } => 2 };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on struct 'S'");
    expectDiagnostic(
        "struct scalar field witness uses type placeholder",
        R"(namespace WitnessStructScalar;
           public struct S { public i32 N; }
           public enum W { A(S), B }
           private i32 F(W w) => match (w) { W.B => 0 };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on enum 'W'; missing A (for example WitnessStructScalar.W.A(WitnessStructScalar.S { N: <i32> }))");
    expectDiagnostic(
        "generic enum concrete payload witness",
        R"(namespace WitnessGenericEnum;
           public enum Box<T> { Value(T), Empty }
           private i32 Read(Box<bool> b) => match (b) {
               Box.Value(false) => 1,
               Box.Empty => 0,
           };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on enum 'Box'; missing Value (for example WitnessGenericEnum.Box<bool>.Value(true))");
    expectDiagnostic(
        "generic struct concrete field witness",
        R"(namespace WitnessGenericStruct;
           public enum Color { Red, Green }
           public struct Box<T> { public T Value; }
           private i32 F(Box<Color> b) => match (b) { Box { Value: Color.Red } => 1 };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on struct 'Box<Color>' (for example WitnessGenericStruct.Box<WitnessGenericStruct.Color> { Value: WitnessGenericStruct.Color.Green })");

    // Scalar range coverage: full-domain and union coverage is total, while
    // partial range/literal matches omit the placeholder witness.
    expectNoErrors(
        "u32 open range payload exhaustive",
        R"(namespace WitnessRangeOpen;
           public enum E { A(u32) }
           private i32 F(E e) => match (e) { E.A(0..) => 1 };
           public i32 Main() => 0;)");
    expectNoErrors(
        "u32 union range payload exhaustive",
        R"(namespace WitnessRangeUnion;
           public enum E { A(u32) }
           private i32 F(E e) => match (e) { E.A(0..=100) => 1, E.A(101..) => 2 };
           public i32 Main() => 0;)");
    expectNoErrors(
        "u32 Or union range payload exhaustive",
        R"(namespace WitnessRangeOr;
           public enum E { A(u32) }
           private i32 F(E e) => match (e) { E.A(0..=100 | 101..) => 1 };
           public i32 Main() => 0;)");
    expectNoErrors(
        "top-level u32 union range exhaustive",
        R"(namespace WitnessTopRangeUnion;
           private i32 F(u32 x) => match (x) { 0..=100 => 1, 101.. => 2 };
           public i32 Main() => 0;)");
    expectNoErrors(
        "top-level signed union range exhaustive",
        R"(namespace WitnessTopSignedRange;
           private i32 F(i32 x) => match (x) { ..=-1 => 1, 0.. => 2 };
           public i32 Main() => 0;)");
    expectDiagnostic(
        "nested scalar range partial omits witness",
        R"(namespace WitnessRangePartial;
           public enum E { A(u32), B }
           private i32 F(E e) => match (e) { E.A(0..=100) => 1, E.B => 0 };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on enum 'E'; missing A");
    expectDiagnostic(
        "top-level scalar range partial omits witness",
        R"(namespace WitnessTopRangePartial;
           private i32 F(u32 x) => match (x) { 0..=100 => 1 };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on 'u32'; add a wildcard, binding, or else arm");

    // Unsupported/malformed columns reject witness formatting rather than
    // emitting <error>, <void>, array, or delegate placeholders.
    {
        Diagnostics diags;
        analyzeSource(R"(namespace WitnessBadError;
            public enum Bad { A(Nope, bool), B }
            private i32 F(Bad b) => match (b) { Bad.A(_, true) => 1, Bad.B => 0 };
            public i32 Main() => 0;)", diags);
        check(hasCode(diags, "E0205"), "error column still reports E0205");
        check(hasExactDiagnostic(diags, "E0423",
                                 "non-exhaustive match on enum 'Bad'; missing A"),
              "error column omits witness");
    }
    {
        Diagnostics diags;
        analyzeSource(R"(namespace WitnessBadVoid;
            public enum Bad { A(void, bool), B }
            private i32 F(Bad b) => match (b) { Bad.A(_, true) => 1, Bad.B => 0 };
            public i32 Main() => 0;)", diags);
        check(hasCode(diags, "E0426"), "void column still reports E0426");
        check(hasExactDiagnostic(diags, "E0423",
                                 "non-exhaustive match on enum 'Bad'; missing A"),
              "void column omits witness");
    }
    expectDiagnostic(
        "array column omits witness",
        R"(namespace WitnessBadArray;
           public enum Bad { A([i32; 3], bool), B }
           private i32 F(Bad b) => match (b) { Bad.A(_, true) => 1, Bad.B => 0 };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on enum 'Bad'; missing A");
    expectDiagnostic(
        "missing array payload variant omits witness",
        R"(namespace WitnessBadArrayVariant;
           public enum Bad { A([i32; 3]), B }
           private i32 F(Bad b) => match (b) { Bad.B => 0 };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on enum 'Bad'; missing A");
    expectDiagnostic(
        "delegate column omits witness",
        R"(namespace WitnessBadDelegate;
           public delegate i32 D();
           public struct S { public D P; public bool Flag; }
           public enum Bad { A(S), B }
           private i32 F(Bad b) => match (b) { Bad.A(S { P: _, Flag: true }) => 1, Bad.B => 0 };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on enum 'Bad'; missing A");
    expectDiagnostic(
        "missing delegate payload variant omits witness",
        R"(namespace WitnessBadDelegateVariant;
           public delegate i32 D();
           public struct S { public D P; }
           public enum Bad { A(S), B }
           private i32 F(Bad b) => match (b) { Bad.B => 0 };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on enum 'Bad'; missing A");

    // Cross-namespace witnesses qualify nominal names unless imported, and
    // omit fields that are private at the match site.
    const std::string crossLib = R"(namespace A;
        public enum Color { Red, Green, Blue }
        public enum Paint { Solid(Color), Clear }
        public struct Spec { public Color C; private bool Secret; })";
    expectDiagnosticFiles(
        "cross-namespace witness qualifies enum names",
        {crossLib, R"(namespace B;
            private i32 F(A.Paint p) => match (p) {
                A.Paint.Solid(A.Color.Red) => 1,
                A.Paint.Solid(A.Color.Green) => 2,
                A.Paint.Clear => 0,
            };
            public i32 Main() => 0;)"},
        "E0423",
        "non-exhaustive match on enum 'Paint'; missing Solid (for example A.Paint.Solid(A.Color.Blue))");
    expectDiagnosticFiles(
        "cross-namespace witness still qualifies names imported by namespace using",
        {crossLib, R"(namespace B;
            using A;
            private i32 F(Paint p) => match (p) {
                Paint.Solid(Color.Red) => 1,
                Paint.Solid(Color.Green) => 2,
                Paint.Clear => 0,
            };
            public i32 Main() => 0;)"},
        "E0423",
        "non-exhaustive match on enum 'Paint'; missing Solid (for example A.Paint.Solid(A.Color.Blue))");
    expectDiagnosticFiles(
        "cross-namespace witness still qualifies names imported selectively",
        {crossLib, R"(namespace B;
            using A.Paint;
            using A.Color;
            private i32 F(Paint p) => match (p) {
                Paint.Solid(Color.Red) => 1,
                Paint.Solid(Color.Green) => 2,
                Paint.Clear => 0,
            };
            public i32 Main() => 0;)"},
        "E0423",
        "non-exhaustive match on enum 'Paint'; missing Solid (for example A.Paint.Solid(A.Color.Blue))");
    {
        Diagnostics diags;
        analyzeSources({crossLib, R"(namespace B;
            private i32 G(A.Spec s) => match (s) { A.Spec { C: A.Color.Red } => 1 };
            public i32 Main() => 0;)"}, diags);
        check(hasExactDiagnostic(
                  diags, "E0423",
                  "non-exhaustive match on struct 'Spec' (for example A.Spec { C: A.Color.Green })"),
              "cross-namespace struct witness omits private fields");
        for (const auto& d : diags.items()) {
            if (d.code == "E0423") {
                check(d.message.find("Secret") == std::string::npos,
                      "cross-namespace witness does not leak private field names");
            }
        }
    }
    expectDiagnosticFiles(
        "local namespace declaration does not make imported enum unqualified",
        {crossLib, R"(namespace B;
            using A;
            public enum Color { Yellow }
            private i32 F(A.Paint p) => match (p) {
                A.Paint.Solid(A.Color.Red) => 1,
                A.Paint.Solid(A.Color.Green) => 2,
                A.Paint.Clear => 0,
            };
            public i32 Main() => 0;)"},
        "E0423",
        "non-exhaustive match on enum 'Paint'; missing Solid (for example A.Paint.Solid(A.Color.Blue))");
    expectDiagnosticFiles(
        "ambiguous namespace imports still use qualified witness",
        {crossLib, R"(namespace C;
            public enum Color { Red, Green, Blue })",
         R"(namespace B;
            using A;
            using C;
            private i32 F(A.Paint p) => match (p) {
                A.Paint.Solid(A.Color.Red) => 1,
                A.Paint.Solid(A.Color.Green) => 2,
                A.Paint.Clear => 0,
            };
            public i32 Main() => 0;)"},
        "E0423",
        "non-exhaustive match on enum 'Paint'; missing Solid (for example A.Paint.Solid(A.Color.Blue))");
    expectDiagnosticFiles(
        "namespace alias shadowing imported enum keeps qualified witness",
        {crossLib, R"(namespace B;
            using A;
            using A as Color;
            private i32 F(A.Paint p) => match (p) {
                A.Paint.Solid(A.Color.Red) => 1,
                A.Paint.Solid(A.Color.Green) => 2,
                A.Paint.Clear => 0,
            };
            public i32 Main() => 0;)"},
        "E0423",
        "non-exhaustive match on enum 'Paint'; missing Solid (for example A.Paint.Solid(A.Color.Blue))");
    expectDiagnosticFiles(
        "generic type parameter does not make imported enum unqualified",
        {crossLib, R"(namespace B;
            using A;
            private i32 F<Color>(A.Paint p) => match (p) {
                A.Paint.Solid(A.Color.Red) => 1,
                A.Paint.Solid(A.Color.Green) => 2,
                A.Paint.Clear => 0,
            };
            public i32 Main() => F::<i32>(A.Paint.Clear);)"},
        "E0423",
        "non-exhaustive match on enum 'Paint'; missing Solid (for example A.Paint.Solid(A.Color.Blue)) (in generic instantiation 'F<i32>')");
    expectDiagnosticFiles(
        "concrete struct generic method type parameter uses qualified witness",
        {crossLib, R"(namespace B;
            using A;
            public struct Host {
                public i32 X;
                public i32 F<Color>(A.Paint p) => match (p) {
                    A.Paint.Solid(A.Color.Red) => 1,
                    A.Paint.Solid(A.Color.Green) => 2,
                    A.Paint.Clear => 3,
                };
            }
            public i32 Main() { Host h = Host(0); return h.F::<i32>(A.Paint.Clear); })"},
        "E0423",
        "non-exhaustive match on enum 'Paint'; missing Solid (for example A.Paint.Solid(A.Color.Blue)) (in generic instantiation 'Host.F<i32>')");
    expectDiagnosticFiles(
        "generic struct method type parameter uses qualified witness",
        {crossLib, R"(namespace B;
            using A;
            public struct Host<T> {
                public T X;
                public i32 F<Color>(A.Paint p) => match (p) {
                    A.Paint.Solid(A.Color.Red) => 1,
                    A.Paint.Solid(A.Color.Green) => 2,
                    A.Paint.Clear => 3,
                };
            }
            public i32 Main() { Host<i32> h = Host::<i32>(0); return h.F::<i32>(A.Paint.Clear); })"},
        "E0423",
        "non-exhaustive match on enum 'Paint'; missing Solid (for example A.Paint.Solid(A.Color.Blue)) (in generic instantiation 'Host<i32>.F<i32>')");
    expectDiagnosticFiles(
        "enum generic method type parameter uses qualified witness",
        {crossLib, R"(namespace B;
            using A;
            public enum Host {
                Unit,
                public i32 F<Color>(A.Paint p) => match (p) {
                    A.Paint.Solid(A.Color.Red) => 1,
                    A.Paint.Solid(A.Color.Green) => 2,
                    A.Paint.Clear => 3,
                };
            }
            public i32 Main() => Host.Unit.F::<i32>(A.Paint.Clear);)"},
        "E0423",
        "non-exhaustive match on enum 'Paint'; missing Solid (for example A.Paint.Solid(A.Color.Blue)) (in generic instantiation 'Host.F<i32>')");
    expectDiagnosticFiles(
        "impl generic method type parameter uses qualified witness",
        {crossLib, R"(namespace B;
            using A;
            public interface I {
                i32 F<Color>(A.Paint p);
            }
            public struct Host {
                public i32 X;
            }
            impl I for Host {
                i32 F<Color>(A.Paint p) => match (p) {
                    A.Paint.Solid(A.Color.Red) => 1,
                    A.Paint.Solid(A.Color.Green) => 2,
                    A.Paint.Clear => 3,
                };
            }
            public i32 Main() { Host h = Host(0); return h.F::<i32>(A.Paint.Clear); })"},
        "E0423",
        "non-exhaustive match on enum 'Paint'; missing Solid (for example A.Paint.Solid(A.Color.Blue)) (in generic instantiation 'Host.F<i32>')");
    expectDiagnosticFiles(
        "interface default generic method type parameter uses qualified witness",
        {crossLib, R"(namespace B;
            using A;
            public interface I {
                i32 Base();
                i32 F<Color>(A.Paint p) => match (p) {
                    A.Paint.Solid(A.Color.Red) => 1,
                    A.Paint.Solid(A.Color.Green) => 2,
                    A.Paint.Clear => 3,
                };
            }
            public struct Host {
                public i32 X;
            }
            impl I for Host {
                i32 Base() => this.X;
            }
            public i32 Main() { Host h = Host(0); return h.F::<i32>(A.Paint.Clear); })"},
        "E0423",
        "non-exhaustive match on enum 'Paint'; missing Solid (for example A.Paint.Solid(A.Color.Blue)) (in generic instantiation 'Host.F<i32>')");

    expectDiagnostic(
        "same-namespace generic type parameter shadow still qualifies type args",
        R"(namespace Shadow;
           public enum Color { Red, Green, Blue }
           public enum Box<T> { Value(T), Empty }
           private i32 F<Color>(Shadow.Box<Shadow.Color> b) =>
               match (b) { Shadow.Box.Value(_) => 1 };
           public i32 Main() => F::<i32>(Shadow.Box::<Shadow.Color>.Empty);)",
        "E0423",
        "non-exhaustive match on enum 'Box'; missing Empty (for example Shadow.Box<Shadow.Color>.Empty) (in generic instantiation 'F<i32>')");

    std::string deepNestedType = "bool";
    for (int i = 0; i < 70; ++i) {
        deepNestedType = "A.Box<" + deepNestedType + ">";
    }
    const std::string deepNestedApp =
        "namespace B; private i32 F(" + deepNestedType +
        " b) => match (b) { A.Box.Value(_) => 1 }; public i32 Main() => 0;";
    expectDiagnosticFiles(
        "deep nested foreign type arguments omit witness at display depth cap",
        {std::string("namespace A; public enum Box<T> { Value(T), Empty }"), deepNestedApp},
        "E0423",
        "non-exhaustive match on enum 'Box'; missing Empty");

    expectDiagnostic(
        "root-namespace generic type parameter shadow omits witness",
        R"(public enum Color { Red, Green }
           public enum Box<T> { Value(T), Empty }
           public struct Holder { public Box<Color> B; }
           public enum Outer { Some(Holder), None }
           private i32 F<Color>(Outer o) => match (o) {
               Outer.Some(Holder { B: Box.Value(_) }) => 1,
               Outer.None => 0,
           };
           public i32 Main() => F::<i32>(Outer.None);)",
        "E0423",
        "non-exhaustive match on enum 'Outer'; missing Some (in generic instantiation 'F<i32>')");
    expectDiagnosticFiles(
        "namespace alias shadowing qualified prefix omits witness",
        {R"(namespace X;
            public enum Dummy { D })",
         R"(namespace B;
            using X as B;
            public enum Color { Red, Green, Blue }
            public enum Paint { Solid(Color), Clear }
            private i32 F(Paint p) => match (p) {
                Paint.Solid(Color.Red) => 1,
                Paint.Solid(Color.Green) => 2,
                Paint.Clear => 0,
            };
            public i32 Main() => 0;)"},
        "E0423",
        "non-exhaustive match on enum 'Paint'; missing Solid");

    expectDiagnostic(
        "closure inside root generic function inherits type parameter shadow",
        R"(public delegate i32 Check(i32 x);
           public enum Color { Red, Green }
           public enum Box<T> { Value(T), Empty }
           public struct Holder { public Box<Color> B; }
           public enum Outer { Some(Holder), None }
           private i32 F<Color>() {
               Check c = (i32 x) => {
                   Outer o = Outer.None;
                   match (o) {
                       Outer.Some(Holder { B: Box.Value(_) }) => { return 1; }
                       Outer.None => { return 0; }
                   }
                   return x;
               };
               return c(0);
           }
           public i32 Main() => F::<i32>();)",
        "E0423",
        "non-exhaustive match on enum 'Outer'; missing Some (in generic instantiation 'F<i32>')");
    expectDiagnostic(
        "unrelated same-name generic interface method does not suppress witness",
        R"(public enum Color { Red, Green }
           public interface I { i32 F<Color>(Color x); }
           private i32 F(Color c) => match (c) { Color.Red => 1 };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on enum 'Color'; missing Green (for example Color.Green)");

    // Composite array type arguments and Or scalar wildcard alternatives format
    // and resolve correctly in witnesses.
    expectDiagnosticFiles(
        "array type argument in generic enum witness qualifies element namespace",
        {R"(namespace A;
            public enum Color { Red, Green }
            public enum Box<T> { Value(T), Empty })",
         R"(namespace B;
            private i32 F(A.Box<[A.Color; 2]> b) => match (b) { A.Box.Value(_) => 1 };
            public i32 Main() => 0;)"},
        "E0423",
        "non-exhaustive match on enum 'Box'; missing Empty (for example A.Box<[A.Color; 2]>.Empty)");
    expectDiagnostic(
        "scalar Or wildcard alternative restores total witness",
        R"(namespace WitnessOrScalarWildcard;
           public enum E { A(i32, bool), B }
           private i32 F(E e) => match (e) { E.A(1 | _, true) => 1, E.B => 0 };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on enum 'E'; missing A (for example WitnessOrScalarWildcard.E.A(<i32>, false))");

    // Integer scalar partition witnesses pick a concrete uncovered scalar value.
    expectDiagnostic(
        "integer partition missing cell witness",
        R"(namespace WitnessIntPartition;
           public struct S { public i32 N; public bool B; }
           private i32 F(S s) => match (s) {
               S { N: ..=5, B: true } => 1,
               S { N: 6.., B: true } => 2,
               S { N: ..=5, B: false } => 3,
           };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on struct 'S' (for example WitnessIntPartition.S { N: 6, B: false })");
    expectDiagnostic(
        "empty open-start range row does not fill missing partition cell",
        R"(namespace WitnessEmptyRangeRow;
           public struct S { public u32 N; public bool B; }
           private i32 F(S s) => match (s) {
               S { N: ..=5, B: true } => 1,
               S { N: 6.., B: true } => 2,
               S { N: ..=5, B: false } => 3,
               S { N: ..0, B: false } => 4,
           };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on struct 'S' (for example WitnessEmptyRangeRow.S { N: 6, B: false })");
    expectDiagnostic(
        "enum integer partition missing cell witness",
        R"(namespace WitnessIntEnum;
           public enum E { A(i32, bool), B }
           private i32 F(E e) => match (e) {
               E.A(..=5, true) => 1,
               E.A(6.., true) => 2,
               E.A(..=5, false) => 3,
               E.B => 4,
           };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on enum 'E'; missing A (for example WitnessIntEnum.E.A(6, false))");
    expectDiagnostic(
        "partial signed integer partition stays non-exhaustive with negative witness",
        R"(namespace WitnessIntSignedPartial;
           public struct S { public i32 N; public bool B; }
           private i32 F(S s) => match (s) {
               S { N: 0..=5, B: true } => 1,
               S { N: 6.., B: true } => 2,
               S { N: 0..=5, B: false } => 3,
               S { N: 6.., B: false } => 4,
           };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on struct 'S' (for example WitnessIntSignedPartial.S { N: -2147483648, B: false })");
    std::string intCellCapSource =
        "namespace WitnessIntCellCap; public struct S { public i32 N; public bool B; } "
        "private i32 F(S s) => match (s) { ";
    for (int k = 0; k < 129; ++k) {
        if (k != 0) intCellCapSource += ", ";
        intCellCapSource += "S { N: " + std::to_string(2 * k) + ", B: true }";
    }
    intCellCapSource += " => 1 }; public i32 Main() => 0;";
    expectDiagnostic("integer partition cell cap omits witness and keeps old message",
                     intCellCapSource, "E0423",
                     "non-exhaustive match on struct 'S'");

    // Top-level scalar placeholders are not values/patterns and are omitted.
    expectDiagnostic(
        "top-level scalar literal suffix omitted",
        R"(namespace WitnessTopScalar;
           private i32 F(i32 x) => match (x) { 1 => 1 };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on 'i32'; add a wildcard, binding, or else arm");
    expectDiagnostic(
        "top-level guarded scalar placeholder suffix omitted",
        R"(namespace WitnessTopScalarGuard;
           private bool Flag() => false;
           private i32 F(i32 x) => match (x) { 1 if Flag() => 1 };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on 'i32'; add a wildcard, binding, or else arm");
    expectDiagnostic(
        "top-level bool witness still uses literal",
        R"(namespace WitnessTopBool;
           private i32 F(bool b) => match (b) { true => 1 };
           public i32 Main() => 0;)",
        "E0423",
        "non-exhaustive match on 'bool'; add a wildcard, binding, or else arm (for example false)");

    // Depth-cap exhaustion returns Unknown, omitting the witness and keeping
    // the original diagnostic unchanged.
    std::string depthSource = "namespace WitnessDepth; public enum E0 { A, B } ";
    for (int level = 1; level <= 130; ++level) {
        const std::string prev = "E" + std::to_string(level - 1);
        const std::string cur = "E" + std::to_string(level);
        depthSource += "public enum " + cur + " { A(" + prev + "), B(" + prev + ") } ";
    }
    std::string depthPattern = "E0.A";
    for (int level = 1; level <= 130; ++level) {
        depthPattern = "E" + std::to_string(level) + ".A(" + depthPattern + ")";
    }
    depthSource += "private i32 F(E130 e) => match (e) { " + depthPattern +
                   " => 1 }; public i32 Main() => 0;";
    expectDiagnostic("depth cap omits witness and keeps old message", depthSource, "E0423",
                     "non-exhaustive match on enum 'E130'; missing A, B");

    // Row-cap exhaustion: more initial rows than the matrix row limit.
    std::string rowCapSource =
        "namespace WitnessRowCap; private i32 F(str s) => match (s) { ";
    for (int i = 0; i < 4097; ++i) {
        if (i != 0) rowCapSource += ", ";
        rowCapSource += "\"s" + std::to_string(i) + "\"";
    }
    rowCapSource += " => 1 }; public i32 Main() => 0;";
    expectDiagnostic("row cap omits witness and keeps old message", rowCapSource, "E0423",
                     "non-exhaustive match on 'str'; add a wildcard, binding, or else arm");

    // Work-cap exhaustion: 18 bool columns branch over the product matrix
    // until the global matrix work budget is exceeded.
    std::string workFields;
    std::string workWildcards;
    for (int i = 0; i < 18; ++i) {
        if (i != 0) {
            workFields += ", ";
            workWildcards += ", ";
        }
        workFields += "bool";
        workWildcards += "_";
    }
    workFields += ", E0";
    const std::string workSource =
        "namespace WitnessWorkCap; public enum E0 { A, B } public enum E { Pair(" + workFields +
        ") } private i32 F(E e) => match (e) { E.Pair(" + workWildcards +
        ", E0.A), E.Pair(" + workWildcards + ", E0.B) => 1 }; public i32 Main() => 0;";
    expectDiagnostic("work cap omits witness and keeps old message", workSource, "E0423",
                     "non-exhaustive match on enum 'E'; missing Pair");

    // Or-pass cap: manually nested Or alternatives beyond the matrix pass cap.
    {
        Diagnostics diags;
        Program program = parse(R"(namespace WitnessPassCap;
            private i32 F(bool b) { match (b) { true => { return 1; } } return 0; }
            public i32 Main() => 0;)", diags);
        if (check(!diags.hasErrors(), "parse Or-pass cap source")) {
            Function* matchFn = nullptr;
            for (auto& fn : program.functions) {
                if (fn && fn->name == "F") {
                    matchFn = fn.get();
                    break;
                }
            }
            Pattern* root = nullptr;
            if (matchFn && matchFn->body && !matchFn->body->stmts.empty()) {
                Stmt* matchStmt = matchFn->body->stmts.at(0).get();
                if (matchStmt && matchStmt->kind == Stmt::Kind::Match &&
                    !matchStmt->arms.empty() && !matchStmt->arms.at(0).patterns.empty()) {
                    root = &matchStmt->arms.at(0).patterns.at(0);
                }
            }
            if (check(root != nullptr, "locate Or-pass cap match pattern")) {
                const SourceLoc loc = root->loc;
                const auto makeTrueLiteral = [&]() {
                    auto literal = std::make_unique<Pattern>();
                    literal->kind = Pattern::Kind::Literal;
                    literal->loc = loc;
                    literal->literalIsBool = true;
                    literal->literalValue = 1;
                    literal->literalBits = 1;
                    return literal;
                };
                std::unique_ptr<Pattern> chain = makeTrueLiteral();
                for (int i = 0; i < 65; ++i) {
                    auto orNode = std::make_unique<Pattern>();
                    orNode->kind = Pattern::Kind::Or;
                    orNode->loc = loc;
                    orNode->alternatives.push_back(std::move(chain));
                    orNode->alternatives.push_back(makeTrueLiteral());
                    chain = std::move(orNode);
                }
                *root = std::move(*chain);
                Sema sema(program, diags, false);
                sema.analyze();
                check(hasExactDiagnostic(
                          diags, "E0423",
                          "non-exhaustive match on 'bool'; add a wildcard, binding, or else arm"),
                      "Or-pass cap omits witness and keeps old message");
            }
        }
    }

    // Erroring patterns do not leak into the witness or crash the search.
    {
        Diagnostics diags;
        analyzeSource(R"(namespace WitnessMalformed;
            public enum Color { Red, Green }
            private i32 F(Color c) => match (c) { Color.Red => 1, Color.Nope => 2 };
            public i32 Main() => 0;)", diags);
        check(hasCode(diags, "E0412") && hasCode(diags, "E0421"),
              "malformed variant pattern still reports E0412/E0421");
        check(hasExactDiagnostic(
                  diags, "E0423",
                  "non-exhaustive match on enum 'Color'; missing Green (for example WitnessMalformed.Color.Green)"),
              "malformed pattern witness uses only valid missing variant");
    }
    {
        Diagnostics diags;
        analyzeSource(R"(namespace WitnessMalformedArity;
            public enum Result { Ok(i32), Err }
            private i32 F(Result r) => match (r) {
                Result.Ok(1, 2) => 1,
                Result.Err => 0,
            };
            public i32 Main() => 0;)", diags);
        check(hasCode(diags, "E0429"), "arity-error pattern reports E0429");
        check(!hasCode(diags, "E0423"),
              "arity-error binding pattern still counts as covered (no E0423)");
    }
}

void testPrivacy() {
    const std::string def = "namespace Lib; public struct S { private i32 N; }";
    const std::string use =
        "private i32 Read(S s) => match (s) { S { N } => N }; public i32 Main() => 0;";
    analyzeFiles({def, "namespace Lib; " + use});
    analyzeFiles({def, "namespace App; using Lib; " + use}, "E0442");
}

void testRanges() {
    const std::string clean = R"(
        namespace Rng;
        public enum Tok { Num(i32), Other }
        public struct Pair { public i32 X; public i32 Y; }
        private i32 A(i32 x) => match (x) {
            -10..=-5 => 1,
            0..=9 => 2,
            10..20 => 3,
            _ => 0,
        };
        private i32 B(i64 x) => match (x) { -1000000000000..=-1 => 1, 0..1000000000000 => 2, _ => 0 };
        private i32 C(u64 x) => match (x) { 0..=9 => 1, 10..=4294967296 => 2, _ => 0 };
        private i32 D(Tok t) => match (t) { Tok.Num(100..=199) => 1, Tok.Other => 2, else => 0 };
        private i32 E(Pair p) => match (p) { Pair { X: 1..=5, Y: 10..20 } => 1, _ => 0 };
        private i32 F<T>(T unused, i32 x) => match (x) { 0..=9 => 1, _ => 0 };
        public const i32 Lo = 5;
        public const i32 Hi = 9;
        public const i32 Limit = 40;
        private i32 G(i32 x) => match (x) {
            Rng.Lo..=Rng.Hi => 1,
            30..=Rng.Limit => 2,
            _ => 0,
        };
        private i32 H(i32 x) => match (x) { 0..2 => 1, 2..4 => 2, 4..=5 => 3, _ => 0 };
        private i32 O(i32 x) => match (x) { ..-10 => 1, -10..0 => 2, 0..Rng.Lo => 3, Rng.Lo.. => 4 };
        private i32 P(u32 x) => match (x) { 0.. => 1 };
        private i32 Q(i32 x) { const i32 N = 7; return match (x) { ..N => 1, N.. => 2 }; }
        public i32 Main() => 0;
    )";
    analyzeFiles({clean});
    const std::string prefix = "namespace Rng; private i32 F(i32 x) => ";
    analyzeFiles({prefix + "match (x) { 5..=4 => 1, _ => 0 };"}, "E0440");
    analyzeFiles({prefix + "match (x) { 5..5 => 1, _ => 0 };"}, "E0440");
    analyzeFiles({prefix + "match (x) { 1..=3 => 1, 2 => 2, _ => 0 };"}, "E0422");
    analyzeFiles({prefix + "match (x) { 2 => 1, 1..=3 => 2, _ => 0 }; public i32 Main() => 0;"});
    analyzeFiles({prefix + "match (x) { 0..=99999999999999999999999 => 1, _ => 0 };"}, "E0302");
    analyzeFiles({prefix + "match (x) { 0..=1 | 1..=2 => 1, _ => 0 }; public i32 Main() => 0;"});
    analyzeFiles({"namespace Rng; private i32 F(u32 x) => match (x) { -1..=3 => 1, _ => 0 };"}, "E0310");
    analyzeFiles({"namespace Rng; private i32 F(bool b) => match (b) { true..=false => 1, _ => 0 };"}, "E0440");
    analyzeFiles({R"(namespace Rng; private i32 F(str s) => match (s) { "a"..="z" => 1, _ => 0 };)"}, "E0440");
    analyzeFiles({R"(namespace Rng; public struct P { public i32 X; } private i32 F(P p) => match (p) { P { X: 1..=2 } => 1, _ => 0 }; public i32 Main() => 0;)"});
    analyzeFiles({"namespace Rng; private i32 F(i32 x) => match (x) { 1..=3 if x > 1 => 1, 2..=4 => 2, _ => 0 }; public i32 Main() => 0;"});
    analyzeFiles({"namespace Rng; private i32 F(i32 x) => match (x) { 0..=Nope => 1, _ => 0 }; public i32 Main() => 0;"}, "E0465");
    analyzeFiles({"namespace Rng; public const str S = \"x\"; private i32 F(i32 x) => match (x) { 0..=S => 1, _ => 0 }; public i32 Main() => 0;"}, "E0310");
    analyzeFiles({"namespace Rng; public const i32 Lo = 9; public const i32 Hi = 5; private i32 F(i32 x) => match (x) { Lo..=Hi => 1, _ => 0 }; public i32 Main() => 0;"}, "E0440");
    analyzeFiles({"namespace Rng; public const i32 K = 3; private i32 F(i32 x) => match (x) { 1..=5 => 1, K => 2, _ => 0 }; public i32 Main() => 0;"}, "E0422");
    analyzeFiles({"namespace Rng; private i32 F(i32 x) => match (x) { .. => 1, _ => 0 }; public i32 Main() => 0;"}, "E0440");
    analyzeFiles({"namespace Rng; private i32 F(i32 x) => match (x) { 5..= => 1, _ => 0 }; public i32 Main() => 0;"}, "E0440");
    analyzeFiles({"namespace Rng; private i32 F(i32 x) => match (x) { 0.. => 1, 5 => 2, _ => 0 }; public i32 Main() => 0;"}, "E0422");
    analyzeFiles({"namespace Rng; private i32 F(i32 x) => match (x) { ..=5 => 1, 3.. => 2 }; public i32 Main() => 0;"});
    const auto expectCleanSource = [&](std::string_view label, const std::string& source) {
        Diagnostics diags;
        analyzeSource(source, diags);
        if (!check(!diags.hasErrors(), label)) {
            for (const auto& diagnostic : diags.items()) {
                std::cerr << diagnostic.code << ": " << diagnostic.message << '\n';
            }
        }
    };
    const auto expectUnreachable = [&](std::string_view label, const std::string& source,
                                       std::string_view message,
                                       int expectedCount = 1) {
        Diagnostics diags;
        analyzeSource(source, diags);
        int count = 0;
        bool messageOk = true;
        for (const auto& diagnostic : diags.items()) {
            if (diagnostic.code != "E0422") continue;
            ++count;
            if (diagnostic.message != message) messageOk = false;
        }
        const bool ok = count == expectedCount && messageOk &&
                        diags.errorCount() == expectedCount;
        if (!check(ok, label)) {
            for (const auto& diagnostic : diags.items()) {
                std::cerr << diagnostic.code << ": " << diagnostic.message << '\n';
            }
        }
    };
    expectCleanSource(
        "partial overlap: two ranges",
        prefix + "match (x) { 1..=3 => 1, 3..=5 => 2, _ => 0 }; public i32 Main() => 0;");
    expectCleanSource(
        "partial overlap: literal then range in Or",
        prefix + "match (x) { 1 | 1..=3 => 1, _ => 0 }; public i32 Main() => 0;");
    expectCleanSource(
        "partial overlap: ranges in Or",
        prefix + "match (x) { 1..=3 | 3..=5 => 1, _ => 0 }; public i32 Main() => 0;");
    expectCleanSource(
        "full split is exhaustive without wildcard",
        prefix + "match (x) { ..=5 => 1, 6.. => 2 }; public i32 Main() => 0;");
    expectCleanSource(
        "full split in Or is exhaustive without wildcard",
        prefix + "match (x) { ..=5 | 6.. => 1 }; public i32 Main() => 0;");
    expectUnreachable(
        "full split makes wildcard unreachable",
        prefix + "match (x) { ..=5 => 1, 6.. => 2, _ => 3 }; public i32 Main() => 0;",
        "unreachable match pattern");
    expectUnreachable(
        "full split makes binding unreachable",
        prefix + "match (x) { ..=5 => 1, 6.. => 2, y => y }; public i32 Main() => 0;",
        "unreachable match pattern");
    expectUnreachable(
        "full split makes else unreachable",
        prefix + "match (x) { ..=5 => 1, 6.. => 2, else => 3 }; public i32 Main() => 0;",
        "unreachable 'else' after catch-all pattern");
    expectUnreachable(
        "full split makes covered literal unreachable",
        prefix + "match (x) { ..=5 => 1, 6.. => 2, 7 => 3 }; public i32 Main() => 0;",
        "unreachable match pattern");
    expectUnreachable(
        "full split in Or makes later alternative unreachable",
        prefix + "match (x) { ..=5 | 6.. | 7 => 1 }; public i32 Main() => 0;",
        "unreachable match pattern");
    expectUnreachable(
        "fully covered literal after range",
        prefix + "match (x) { 1..=3 => 1, 2 => 2, _ => 0 }; public i32 Main() => 0;",
        "unreachable match pattern");
    expectUnreachable(
        "fully covered closed range after open range",
        prefix + "match (x) { ..=5 => 1, 3..=5 => 2, _ => 0 }; public i32 Main() => 0;",
        "unreachable match pattern");
    expectUnreachable(
        "union coverage across multiple earlier ranges",
        prefix + "match (x) { 1..=2 => 1, 3..=4 => 2, 2..=3 => 3, _ => 0 }; public i32 Main() => 0;",
        "unreachable match pattern");
    expectUnreachable(
        "union coverage across multiple earlier ranges (prompt case)",
        prefix + "match (x) { ..=5 => 1, 6..=10 => 2, 7..=8 => 3, _ => 0 }; public i32 Main() => 0;",
        "unreachable match pattern");
    expectUnreachable(
        "fully covered range alternative",
        prefix + "match (x) { 1..=3 | 2..=3 => 1, _ => 0 }; public i32 Main() => 0;",
        "unreachable match pattern");
    expectUnreachable(
        "Or alternative spans earlier Or intervals",
        prefix + "match (x) { 0..=1 | 2..=3 | 1..=2 => 1, _ => 0 }; public i32 Main() => 0;",
        "unreachable match pattern");
    expectUnreachable(
        "fully covered literal alternative in Or",
        prefix + "match (x) { 1..=3 | 2 => 1, _ => 0 }; public i32 Main() => 0;",
        "unreachable match pattern");
    expectCleanSource(
        "guarded range does not cover later range overlap",
        prefix + "match (x) { ..=5 if x > 0 => 1, 3..=5 => 2, _ => 0 }; public i32 Main() => 0;");
    expectCleanSource(
        "guarded range does not cover later split",
        prefix + "match (x) { ..=5 if x > 0 => 1, 6.. => 2, _ => 0 }; public i32 Main() => 0;");
    expectCleanSource(
        "guarded full split does not cover wildcard",
        prefix + "match (x) { ..=5 => 1, 6.. if x > 100 => 2, _ => 3 }; public i32 Main() => 0;");
    expectCleanSource(
        "signed i32 min split exhaustive",
        "namespace Rng; private i32 F(i32 x) => match (x) { ..=-2147483648 => 1, -2147483647.. => 2 }; public i32 Main() => 0;");
    expectUnreachable(
        "signed i32 min split makes wildcard unreachable",
        "namespace Rng; private i32 F(i32 x) => match (x) { ..=-2147483648 => 1, -2147483647.. => 2, _ => 3 }; public i32 Main() => 0;",
        "unreachable match pattern");
    expectCleanSource(
        "signed i32 max full-domain lower split exhaustive",
        "namespace Rng; private i32 F(i32 x) => match (x) { -2147483648.. => 1 }; public i32 Main() => 0;");
    expectCleanSource(
        "unsigned u32 max split exhaustive",
        "namespace Rng; private i32 F(u32 x) => match (x) { 0..=4294967294 => 1, 4294967295.. => 2 }; public i32 Main() => 0;");
    expectUnreachable(
        "unsigned u32 max split makes wildcard unreachable",
        "namespace Rng; private i32 F(u32 x) => match (x) { 0..=4294967294 => 1, 4294967295.. => 2, _ => 3 }; public i32 Main() => 0;",
        "unreachable match pattern");
    expectCleanSource(
        "signed i64 min split exhaustive",
        "namespace Rng; private i32 F(i64 x) => match (x) { ..=-9223372036854775808 => 1, -9223372036854775807.. => 2 }; public i32 Main() => 0;");
    expectCleanSource(
        "unsigned u64 max split exhaustive",
        "namespace Rng; private i32 F(u64 x) => match (x) { 0..=18446744073709551614 => 1, 18446744073709551615.. => 2 }; public i32 Main() => 0;");
    expectUnreachable(
        "unsigned u64 max split makes wildcard unreachable",
        "namespace Rng; private i32 F(u64 x) => match (x) { 0..=18446744073709551614 => 1, 18446744073709551615.. => 2, _ => 3 }; public i32 Main() => 0;",
        "unreachable match pattern");
    expectCleanSource(
        "empty open-start exclusive min range does not cover",
        "namespace Rng; private i32 F(u32 x) => match (x) { ..0 => 1, 0 => 2, _ => 0 }; public i32 Main() => 0;");
    expectCleanSource(
        "empty signed open-start exclusive min range does not cover",
        "namespace Rng; private i32 F(i32 x) => match (x) { ..-2147483648 => 1, -2147483648 => 2, _ => 0 }; public i32 Main() => 0;");
    expectCleanSource(
        "empty open-start range does not block full split",
        "namespace Rng; private i32 F(u32 x) => match (x) { ..0 => 1, ..=5 => 2, 6.. => 3 }; public i32 Main() => 0;");
    expectUnreachable(
        "empty open-start range precedes unreachable wildcard after full split",
        "namespace Rng; private i32 F(u32 x) => match (x) { ..0 => 1, ..=5 => 2, 6.. => 3, _ => 4 }; public i32 Main() => 0;",
        "unreachable match pattern");
    expectCleanSource(
        "nested partial range overlap stays conservative",
        "namespace Rng; public enum E { A(i32), B } private i32 F(E e) => match (e) { E.A(..=5) => 1, E.A(3..) => 2, E.B => 3 }; public i32 Main() => 0;");
    {
        const std::string ordered =
            "namespace Rng; private i32 F(i32 x) => match (x) { 1..=3 => 1, 2 => 2, 4..=5 => 3, 4 => 4, _ => 0 }; public i32 Main() => 0;";
        Diagnostics diags;
        analyzeSource(ordered, diags);
        int count = 0;
        bool messagesOk = true;
        bool offsetsOrdered = true;
        std::size_t previousOffset = 0;
        for (const auto& diagnostic : diags.items()) {
            if (diagnostic.code != "E0422") continue;
            ++count;
            if (diagnostic.message != "unreachable match pattern") messagesOk = false;
            if (diagnostic.loc.offset <= previousOffset) offsetsOrdered = false;
            previousOffset = diagnostic.loc.offset;
        }
        check(count == 2 && messagesOk && offsetsOrdered &&
                  diags.errorCount() == 2,
              "range diagnostics preserve exact message, count, and source order");
    }
    analyzeFiles({"namespace Rng; private i32 F(u32 x) => match (x) { ..=-1 => 1, _ => 0 }; public i32 Main() => 0;"}, "E0310");
    analyzeFiles({"namespace Rng; private i32 F(u32 x) => match (x) { 0.. => 1 }; public i32 Main() => 0;"});
}

void testProvenance() {
    const std::string defs = R"(
        namespace Prov;
        public interface I { i32 F(); }
        public interface J { i32 G(); }
        public struct S { public i32 X; }
        impl I for S { i32 F() => this.X; }
        impl J for S { i32 G() => 2; }
    )";
    analyzeFiles({defs + R"(
        private i32 FromT<T: I, U: J>(T e, U u) => match (e) {
            x: T => x.F(),
        };
        private i32 FromU<T: I, U: J>(T e, U u) => match (e) {
            x: U => x.F(),
        };
        public i32 Main() { S s = S(1); return FromT::<S, S>(s, s) + FromU::<S, S>(s, s); }
    )"});
    analyzeFiles({defs + R"(
        private i32 Bad<T: I, U: J>(T e, U u) => match (e) {
            x: U => x.G(),
        };
        public i32 Main() { S s = S(1); return Bad::<S, S>(s, s); }
    )"}, "E0403");
}

}

int main() {
    testClone();
    testMutableClone();
    testSlots();
    testMutable();
    testCoverage();
    testCoverageWitness();
    testProvenance();
    testPrivacy();
    testRanges();
    return failures == 0 ? 0 : 1;
}
