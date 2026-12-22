#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "support/diagnostics.h"

#include <iostream>
#include <string>

using namespace nife;

int main() {
    using Kind = Expr::Kind;
    int failures = 0;
    auto check = [&](const std::string& expression, Kind root, Kind child, Kind grandchild) {
        const std::string source = "public i32 Main() { return " + expression + "; }";
        Diagnostics diags;
        Lexer lexer(source, diags);
        Parser parser(lexer.lex(), diags);
        auto program = parser.parse();
        const auto* body = program.functions.empty() ? nullptr : program.functions.front()->body.get();
        const auto* expr = body && body->stmts.size() == 1 ? body->stmts.front()->expr.get() : nullptr;
        if (diags.hasErrors() || !expr || expr->kind != root || !expr->a ||
            expr->a->kind != child || !expr->a->a || expr->a->a->kind != grandchild) {
            std::cerr << "Unexpected parse: " << expression << '\n';
            ++failures;
        }
    };
    check("try f().Field", Kind::Try, Kind::Member, Kind::Call);
    check("(try f()).Field", Kind::Member, Kind::Try, Kind::Call);
    check("try (x) + 1", Kind::Binary, Kind::Try, Kind::Var);
    check("try(x).Field + 1", Kind::Binary, Kind::Member, Kind::Call);
    check("try ().Field + 1", Kind::Binary, Kind::Member, Kind::Call);
    check("try (x, y).Field + 1", Kind::Binary, Kind::Member, Kind::Call);
    return failures != 0;
}
