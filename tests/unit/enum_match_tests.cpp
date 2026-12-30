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
        for (auto& def : part.enums) program.enums.push_back(std::move(def));
        for (auto& fn : part.functions) program.functions.push_back(std::move(fn));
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

void checkClean(const std::string& label, const Diagnostics& diags) {
    check(!diags.hasErrors(), label + " should analyze cleanly");
    if (diags.hasErrors()) {
        for (const auto& d : diags.items()) {
            std::cerr << "  " << d.code << ": " << d.message << '\n';
        }
    }
}

void expectClean(const std::string& label, const std::string& source) {
    Diagnostics diags;
    analyze(source, diags);
    checkClean(label, diags);
}

void expectCode(const std::string& label, const std::string& source, std::string_view code) {
    Diagnostics diags;
    analyze(source, diags);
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

const EnumVariant* variantNamed(const EnumDef& def, std::string_view name) {
    for (const auto& variant : def.variants) {
        if (variant.name == name) return &variant;
    }
    return nullptr;
}

int structIndex(const Program& program, std::string_view name) {
    for (std::size_t i = 0; i < program.structs.size(); ++i) {
        if (program.structs[i] && program.structs[i]->name == name) return static_cast<int>(i);
    }
    return -1;
}

const StructDef* structNamed(const Program& program, std::string_view name) {
    const int index = structIndex(program, name);
    return index < 0 ? nullptr : program.structs[static_cast<std::size_t>(index)].get();
}

const StructField* fieldNamed(const StructDef& def, std::string_view name) {
    for (const auto& field : def.fields) {
        if (field.name == name) return &field;
    }
    return nullptr;
}

const Function* findFree(const Program& program, std::string_view name) {
    for (const auto& fn : program.functions) {
        if (fn && !fn->isMethod && fn->name == name) return fn.get();
    }
    return nullptr;
}

const Function* findMethod(const Program& program, std::string_view owner, std::string_view name) {
    for (const auto& fn : program.functions) {
        if (fn && fn->isMethod && fn->ownerName == owner && fn->name == name) return fn.get();
    }
    return nullptr;
}

const Expr* varInit(const Function& fn, std::string_view name) {
    if (!fn.body) return nullptr;
    for (const auto& stmt : fn.body->stmts) {
        if (stmt && stmt->kind == Stmt::Kind::VarDecl && stmt->name == name) return stmt->expr.get();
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

std::size_t countStmts(const Function& fn, Stmt::Kind kind) {
    if (!fn.body) return 0;
    std::vector<const Stmt*> stmts;
    collectStmts(*fn.body, stmts);
    std::size_t count = 0;
    for (const Stmt* stmt : stmts) {
        if (stmt->kind == kind) ++count;
    }
    return count;
}

bool isEnumValue(const Expr* expr, int enumId, std::string_view name, int variant,
                 std::int32_t discriminant) {
    return expr && expr->kind == Expr::Kind::EnumValue && expr->enumId == enumId &&
           expr->name == name && expr->variant == variant &&
           expr->discriminant == discriminant && expr->type.isEnum() &&
           expr->type.enumId == enumId;
}

bool isEnumPattern(const Pattern& pattern, int enumId, std::string_view path,
                   int variant, std::int32_t discriminant) {
    return !pattern.malformed && pattern.path == path && pattern.enumId == enumId &&
           pattern.variant == variant && pattern.discriminant == discriminant &&
           !pattern.hasBindingList && pattern.bindings.empty();
}

void expectEnumDiag(const std::string& label, const std::string& source, std::string_view code) {
    expectCode(label, source, code);
}

void expectFileDiag(const std::string& label, std::initializer_list<std::string_view> files,
                    std::string_view code) {
    Diagnostics diags;
    analyzeFiles(files, diags);
    check(hasCode(diags, code), label + " should report " + std::string(code));
}

} // namespace

int main() {
    const std::string metadataSource = R"(
namespace Meta;
using std;

public enum Color {
    Red, Green = 5, Blue,
    public i32 Code() => match (this) {
        Color.Red => 0,
        Color.Green => 5,
        else => 6,
    };
    public mut void Set(Color c) { this = c; }
}
private enum Code { Ok, Failed = -1, Min = -2147483648, Max = 2147483647 }
public enum Seq { Base = 5, Next, Reset = -2, AfterReset }

public struct EnumOnly { public Color A; public Code B; }
public struct Padded { public bool Flag; public Color C; }
public struct Mixed12 { public Color C; public i32 N; public Code K; }
public struct Nested { public EnumOnly E; public Color C; }
public struct Box {
    public Color C;
    public Color Get() => C;
    public mut void Set(Color c) { C = c; }
}

private Color Pass(Color c, in Code k, ref Color out) {
    out = k == Code.Failed ? c : Color.Red;
    return c;
}
private i32 UseValues(Color c) {
    Color x = Color.Red;
    Code y = Meta.Code.Failed;
    Color z = c == Color.Red ? Color.Green : Color.Blue;
    Color w = Meta.Color.Blue;
    return x == z ? 1 : (y == Code.Failed && w == Color.Blue ? 2 : 3);
}
private Color MatchFn(Color c) {
    match (c) {
        Color.Red => return Color.Green;
        Color.Green, Color.Blue => { return Color.Blue; }
    }
}
private i32 ExhaustiveAll(Color c) {
    match (c) {
        Color.Red => return 1;
        Color.Green => return 2;
        Color.Blue => return 3;
    }
}
private i32 ExhaustiveElse(Color c) {
    match (c) {
        Color.Red => return 1;
        else => return 2;
    }
}
private Color NestedMatchFn(Color a, Code k) {
    match (a) {
        Color.Red => return MatchFn(k == Code.Ok ? Color.Red : Color.Green);
        else => {
            match (k) {
                Code.Failed => return Color.Blue;
                else => return Color.Green;
            }
        }
    }
}
public i32 Main() { return 0; }
)";

    Diagnostics metadataDiags;
    Program metadata = analyze(metadataSource, metadataDiags);
    check(!metadataDiags.hasErrors(), "metadata source should analyze cleanly");
    if (metadataDiags.hasErrors()) {
        for (const auto& d : metadataDiags.items()) {
            std::cerr << d.code << ": " << d.message << '\n';
        }
        return 1;
    }

    checkEq(metadata.enums.size(), 3, "Program.enums count");
    const int colorId = enumIndex(metadata, "Color");
    const int codeId = enumIndex(metadata, "Code");
    const int seqId = enumIndex(metadata, "Seq");
    check(colorId == 0 && codeId == 1 && seqId == 2, "enum ids follow declaration order");
    const EnumDef* color = enumNamed(metadata, "Color");
    const EnumDef* code = enumNamed(metadata, "Code");
    const EnumDef* seq = enumNamed(metadata, "Seq");
    check(color && code && seq, "enum definitions present");

    if (color && code && seq) {
        checkEq(static_cast<std::uint64_t>(color->id), 0, "Color id");
        check(color->isPublic, "Color is public");
        check(color->namespaceName == "Meta", "Color namespace");
        check(!color->usings.empty() && color->usings.front().path == "std", "Color usings include std");
        checkEq(color->variants.size(), 3, "Color variant count");
        const EnumVariant* red = variantNamed(*color, "Red");
        const EnumVariant* green = variantNamed(*color, "Green");
        const EnumVariant* blue = variantNamed(*color, "Blue");
        check(red && green && blue, "Color variants present");
        if (red && green && blue) {
            checkEq(static_cast<std::uint32_t>(red->value), 0, "Color.Red value");
            check(!red->hasExplicitValue, "Color.Red implicit");
            checkEq(static_cast<std::uint32_t>(green->value), 5, "Color.Green value");
            check(green->hasExplicitValue, "Color.Green explicit");
            checkEq(static_cast<std::uint32_t>(blue->value), 6, "Color.Blue value");
            check(!blue->hasExplicitValue, "Color.Blue implicit after explicit");
        }
        check(color->methods.empty(), "concrete enum does not retain template method storage");
        const Function* codeMethod = findMethod(metadata, "Color", "Code");
        const Function* setMethod = findMethod(metadata, "Color", "Set");
        check(codeMethod && setMethod, "Color methods registered as functions");
        if (codeMethod) {
            check(codeMethod->isMethod && codeMethod->ownerIsEnum, "Color.Code enum method flags");
            check(!codeMethod->mutatesReceiver && codeMethod->isPublic, "Color.Code read-only public");
            check(codeMethod->ownerName == "Color" && codeMethod->ownerId == colorId,
                  "Color.Code owner metadata");
            checkEq(codeMethod->params.size(), 1, "Color.Code hidden receiver count");
            if (!codeMethod->params.empty()) {
                check(codeMethod->params[0].name == "this" &&
                          codeMethod->params[0].mode == Mode::In,
                      "Color.Code hidden receiver In this");
                check(codeMethod->params[0].type.isEnum() &&
                          codeMethod->params[0].type.enumId == colorId,
                      "Color.Code hidden receiver enum type");
            }
            check(codeMethod->returnType == Type::I32, "Color.Code return type");
            check(codeMethod->linkName() == "Meta.Color$Code", "Color.Code link name");
            const Stmt* ret = findStmt(*codeMethod, Stmt::Kind::Return);
            check(ret && ret->expr && ret->expr->kind == Expr::Kind::Match &&
                      ret->expr->type == Type::I32 && ret->expr->exhaustive &&
                      ret->expr->matchArms.size() == 3,
                  "Color.Code match(this) expression");
            if (ret && ret->expr && ret->expr->a) {
                check(ret->expr->a->kind == Expr::Kind::Var && ret->expr->a->name == "this",
                      "Color.Code match scrutinee is this");
            }
        }
        if (setMethod) {
            check(setMethod->isMethod && setMethod->ownerIsEnum && setMethod->mutatesReceiver,
                  "Color.Set mut enum method flags");
            checkEq(setMethod->params.size(), 2, "Color.Set receiver plus parameter");
            if (setMethod->params.size() == 2) {
                check(setMethod->params[0].name == "this" &&
                          setMethod->params[0].mode == Mode::Ref,
                      "Color.Set hidden receiver Ref this");
                check(setMethod->params[1].name == "c" &&
                          setMethod->params[1].type.isEnum() &&
                          setMethod->params[1].type.enumId == colorId,
                      "Color.Set explicit enum parameter");
            }
            check(setMethod->linkName() == "Meta.Color$Set", "Color.Set link name");
        }

        check(!code->isPublic, "Code is private");
        checkEq(static_cast<std::uint64_t>(code->id), 1, "Code id");
        checkEq(code->variants.size(), 4, "Code variant count");
        const EnumVariant* ok = variantNamed(*code, "Ok");
        const EnumVariant* failed = variantNamed(*code, "Failed");
        const EnumVariant* min = variantNamed(*code, "Min");
        const EnumVariant* max = variantNamed(*code, "Max");
        check(ok && failed && min && max, "Code variants present");
        if (ok && failed && min && max) {
            checkEq(static_cast<std::uint32_t>(ok->value), 0, "Code.Ok value");
            checkEq(static_cast<std::uint32_t>(failed->value),
                    static_cast<std::uint32_t>(-1), "Code.Failed value");
            checkEq(static_cast<std::uint32_t>(min->value),
                    static_cast<std::uint32_t>(-2147483648LL), "Code.Min value");
            checkEq(static_cast<std::uint32_t>(max->value), 2147483647u, "Code.Max value");
        }

        checkEq(static_cast<std::uint64_t>(seq->id), 2, "Seq id");
        checkEq(seq->variants.size(), 4, "Seq variant count");
        const EnumVariant* base = variantNamed(*seq, "Base");
        const EnumVariant* next = variantNamed(*seq, "Next");
        const EnumVariant* reset = variantNamed(*seq, "Reset");
        const EnumVariant* afterReset = variantNamed(*seq, "AfterReset");
        check(base && next && reset && afterReset, "Seq variants present");
        if (base && next && reset && afterReset) {
            checkEq(static_cast<std::uint32_t>(base->value), 5, "Seq.Base value");
            checkEq(static_cast<std::uint32_t>(next->value), 6, "Seq.Next increments explicit value");
            checkEq(static_cast<std::uint32_t>(reset->value),
                    static_cast<std::uint32_t>(-2), "Seq.Reset value");
            checkEq(static_cast<std::uint32_t>(afterReset->value),
                    static_cast<std::uint32_t>(-1), "Seq.AfterReset value");
        }
    }

    const StructDef* enumOnly = structNamed(metadata, "EnumOnly");
    const StructDef* padded = structNamed(metadata, "Padded");
    const StructDef* mixed12 = structNamed(metadata, "Mixed12");
    const StructDef* nested = structNamed(metadata, "Nested");
    check(enumOnly && padded && mixed12 && nested, "enum-containing structs present");
    if (enumOnly) {
        checkEq(enumOnly->size, 8, "EnumOnly size");
        checkEq(enumOnly->align, 4, "EnumOnly align");
        const StructField* a = fieldNamed(*enumOnly, "A");
        const StructField* b = fieldNamed(*enumOnly, "B");
        check(a && b, "EnumOnly fields present");
        if (a && b) {
            checkEq(a->offset, 0, "EnumOnly.A offset");
            checkEq(b->offset, 4, "EnumOnly.B offset");
            check(a->type.isEnum() && a->type.enumId == colorId && a->type.name == "Color",
                  "EnumOnly.A resolved enum type");
            check(!a->type.isAggregate(), "enum field is not aggregate");
            check(a->type == Type::enumType(colorId, "Color"), "enum field exact type equality");
            check(b->type.isEnum() && b->type.enumId == codeId && b->type.name == "Code",
                  "EnumOnly.B resolved enum type");
        }
    }
    if (padded) {
        checkEq(padded->size, 8, "Padded size");
        checkEq(padded->align, 4, "Padded align");
        const StructField* flag = fieldNamed(*padded, "Flag");
        const StructField* c = fieldNamed(*padded, "C");
        check(flag && c, "Padded fields present");
        if (flag && c) {
            checkEq(flag->offset, 0, "Padded.Flag offset");
            checkEq(c->offset, 4, "Padded.C offset after padding");
            check(c->type.isEnum() && c->type.enumId == colorId, "Padded.C enum type");
        }
    }
    if (mixed12) {
        checkEq(mixed12->size, 12, "Mixed12 size");
        checkEq(mixed12->align, 4, "Mixed12 align");
        const StructField* c = fieldNamed(*mixed12, "C");
        const StructField* n = fieldNamed(*mixed12, "N");
        const StructField* k = fieldNamed(*mixed12, "K");
        check(c && n && k, "Mixed12 fields present");
        if (c && n && k) {
            checkEq(c->offset, 0, "Mixed12.C offset");
            checkEq(n->offset, 4, "Mixed12.N offset");
            checkEq(k->offset, 8, "Mixed12.K offset");
            check(k->type.isEnum() && k->type.enumId == codeId, "Mixed12.K enum type");
        }
    }
    if (nested) {
        checkEq(nested->size, 12, "Nested size");
        checkEq(nested->align, 4, "Nested align");
        const StructField* e = fieldNamed(*nested, "E");
        const StructField* c = fieldNamed(*nested, "C");
        check(e && c, "Nested fields present");
        if (e && c) {
            checkEq(e->offset, 0, "Nested.E offset");
            checkEq(c->offset, 8, "Nested.C offset");
            check(e->type.isAggregate() && e->type.structId == structIndex(metadata, "EnumOnly"),
                  "Nested.E struct type");
            check(c->type.isEnum() && c->type.enumId == colorId, "Nested.C enum type");
        }
    }

    const Function* boxGet = findMethod(metadata, "Box", "Get");
    const Function* boxSet = findMethod(metadata, "Box", "Set");
    check(boxGet && boxSet, "Box methods present");
    if (boxGet && boxSet) {
        check(boxGet->returnType.isEnum() && boxGet->returnType.enumId == colorId,
              "Box.Get enum return type");
        check(!boxGet->mutatesReceiver, "Box.Get read-only receiver");
        check(boxSet->mutatesReceiver, "Box.Set mutating receiver");
        checkEq(boxSet->params.size(), 2, "Box.Set receiver plus enum param");
        if (boxSet->params.size() == 2) {
            check(boxSet->params[1].type.isEnum() && boxSet->params[1].type.enumId == colorId,
                  "Box.Set enum parameter type");
        }
    }

    const Function* pass = findFree(metadata, "Pass");
    check(pass != nullptr, "Pass function present");
    if (pass) {
        check(pass->returnType.isEnum() && pass->returnType.enumId == colorId,
              "Pass enum return type");
        checkEq(pass->params.size(), 3, "Pass parameter count");
        if (pass->params.size() == 3) {
            check(pass->params[0].mode == Mode::Value && pass->params[0].type.isEnum() &&
                  pass->params[0].type.enumId == colorId, "Pass value enum param");
            check(pass->params[1].mode == Mode::In && pass->params[1].type.isEnum() &&
                  pass->params[1].type.enumId == codeId, "Pass in enum param");
            check(pass->params[2].mode == Mode::Ref && pass->params[2].type.isEnum() &&
                  pass->params[2].type.enumId == colorId, "Pass ref enum param");
        }
    }

    const Function* useValues = findFree(metadata, "UseValues");
    check(useValues != nullptr, "UseValues given");
    if (useValues) {
        const Expr* x = varInit(*useValues, "x");
        const Expr* y = varInit(*useValues, "y");
        const Expr* z = varInit(*useValues, "z");
        const Expr* w = varInit(*useValues, "w");
        check(isEnumValue(x, colorId, "Red", 0, 0), "Color.Red becomes EnumValue Red=0");
        check(isEnumValue(y, codeId, "Failed", 1, -1),
              "Meta.Code.Failed becomes qualified EnumValue Failed=-1");
        check(isEnumValue(w, colorId, "Blue", 2, 6),
              "Meta.Color.Blue becomes qualified EnumValue Blue=6");
        check(z && z->kind == Expr::Kind::Ternary && z->type.isEnum() &&
              z->type.enumId == colorId, "enum ternary type");
        if (z && z->kind == Expr::Kind::Ternary) {
            check(z->a && z->a->kind == Expr::Kind::Binary && z->a->op == TokenKind::EqEq,
                  "enum ternary condition is equality");
            if (z->a && z->a->kind == Expr::Kind::Binary) {
                check(z->a->a && z->a->a->kind == Expr::Kind::Var && z->a->a->type.isEnum() &&
                      z->a->a->type.enumId == colorId, "equality left operand enum var");
                check(isEnumValue(z->a->b.get(), colorId, "Red", 0, 0),
                      "equality right operand EnumValue");
            }
            check(isEnumValue(z->b.get(), colorId, "Green", 1, 5),
                  "ternary then EnumValue Green=5");
            check(isEnumValue(z->c.get(), colorId, "Blue", 2, 6),
                  "ternary else EnumValue Blue=6");
        }
    }

    const Function* matchFn = findFree(metadata, "MatchFn");
    check(matchFn != nullptr, "MatchFn present");
    if (matchFn) {
        const Stmt* match = findStmt(*matchFn, Stmt::Kind::Match);
        check(match != nullptr, "MatchFn has match statement");
        if (match) {
            check(match->expr && match->expr->type.isEnum() &&
                  match->expr->type.enumId == colorId, "match scrutinee enum type");
            check(match->exhaustive, "exhaustive match flagged");
            checkEq(match->arms.size(), 2, "MatchFn arm count");
            if (match->arms.size() == 2) {
                const MatchArm& first = match->arms[0];
                const MatchArm& second = match->arms[1];
                check(!first.isElse, "first arm is pattern arm");
                checkEq(first.patterns.size(), 1, "first arm pattern count");
                check(isEnumPattern(first.patterns[0], colorId, "Color.Red", 0, 0),
                      "first pattern Pattern Red");
                check(first.body && first.body->kind == Stmt::Kind::Return,
                      "first arm non-block body is Return");
                if (first.body && first.body->kind == Stmt::Kind::Return) {
                    check(isEnumValue(first.body->expr.get(), colorId, "Green", 1, 5),
                          "first arm returns EnumValue Green");
                }
                check(!second.isElse, "second arm is pattern arm");
                checkEq(second.patterns.size(), 2, "multi-pattern arm pattern count");
                if (second.patterns.size() == 2) {
                    check(isEnumPattern(second.patterns[0], colorId, "Color.Green", 1, 5),
                          "multi pattern Green=5");
                    check(isEnumPattern(second.patterns[1], colorId, "Color.Blue", 2, 6),
                          "multi pattern Blue=6");
                }
                check(second.body && second.body->kind == Stmt::Kind::Block,
                      "second arm block body");
                if (second.body && second.body->kind == Stmt::Kind::Block) {
                    check(!second.body->stmts.empty() &&
                          second.body->stmts[0]->kind == Stmt::Kind::Return,
                          "second arm block contains return");
                }
            }
        }
    }

    const Function* exhaustiveAll = findFree(metadata, "ExhaustiveAll");
    const Function* exhaustiveElse = findFree(metadata, "ExhaustiveElse");
    if (exhaustiveAll) {
        const Stmt* match = findStmt(*exhaustiveAll, Stmt::Kind::Match);
        check(match && match->exhaustive && match->arms.size() == 3,
              "ExhaustiveAll match has three arms");
    }
    if (exhaustiveElse) {
        const Stmt* match = findStmt(*exhaustiveElse, Stmt::Kind::Match);
        check(match && match->exhaustive && match->arms.size() == 2,
              "ExhaustiveElse match with else");
        if (match && match->arms.size() == 2) {
            check(!match->arms[0].isElse, "ExhaustiveElse first arm pattern");
            check(match->arms[1].isElse && match->arms[1].patterns.empty(),
                  "ExhaustiveElse second arm is else");
        }
    }

    const Function* nestedMatchFn = findFree(metadata, "NestedMatchFn");
    check(nestedMatchFn != nullptr, "NestedMatchFn present");
    if (nestedMatchFn) {
        checkEq(countStmts(*nestedMatchFn, Stmt::Kind::Match), 2, "nested match count");
        const Stmt* outer = findStmt(*nestedMatchFn, Stmt::Kind::Match);
        check(outer && outer->exhaustive && outer->arms.size() == 2,
              "nested outer match shape");
        if (outer && outer->arms.size() == 2) {
            const MatchArm& elseArm = outer->arms[1];
            check(elseArm.isElse && elseArm.body && elseArm.body->kind == Stmt::Kind::Block,
                  "nested outer else arm block");
            if (elseArm.body && elseArm.body->kind == Stmt::Kind::Block &&
                !elseArm.body->stmts.empty()) {
                const Stmt* inner = elseArm.body->stmts[0].get();
                check(inner && inner->kind == Stmt::Kind::Match && inner->exhaustive &&
                      inner->arms.size() == 2, "inner match shape");
            }
        }
    }

    // Enum and match diagnostics.
    expectEnumDiag("duplicate enum name",
                   "namespace Bad; public enum Color { Red } private enum Color { Blue } "
                   "public i32 Main() => 0;", "E0410");
    expectEnumDiag("enum/struct name conflict",
                   "namespace Bad; public struct Color { public i32 X; } "
                   "public enum Color { Red } public i32 Main() => 0;", "E0410");
    expectEnumDiag("enum/function name conflict",
                   "namespace Bad; public i32 Color() => 0; public enum Color { Red } "
                   "public i32 Main() => 0;", "E0410");
    expectEnumDiag("enum/builtin name conflict",
                   "namespace std.Buffer; public enum New { X } public i32 Main() => 0;",
                   "E0410");
    expectEnumDiag("duplicate enum variant",
                   "namespace Bad; public enum Color { Red, Green, Red } public i32 Main() => 0;",
                   "E0411");
    expectEnumDiag("unknown enum variant",
                   "namespace Bad; public enum Color { Red } public i32 Main() { "
                   "Color c = Color.Blue; return 0; }", "E0412");
    expectEnumDiag("member access on enum value",
                   "namespace Bad; public enum Color { Red } public i32 Main() { "
                   "Color c = Color.Red; return c.X; }", "E0412");
    expectEnumDiag("method call on enum value",
                   "namespace Bad; public enum Color { Red } public i32 Main() { "
                   "Color c = Color.Red; return c.Missing(); }", "E0403");
    expectClean("enum method guarded match",
                "namespace Good; public enum Color { Red, Green, "
                "public i32 Score() => match (this) { Color.Red => 1, "
                "Color.Green if true => 2, else => 3, }; } "
                "public i32 Main() { Color c = Color.Green; return c.Score() == 2 ? 0 : 1; }");
    expectEnumDiag("enum method match non-exhaustive",
                   "namespace Bad; public enum Color { Red, Blue, "
                   "public i32 Bad() => match (this) { Color.Red => 0 }; } "
                   "public i32 Main() => 0;", "E0423");
    expectEnumDiag("enum method unknown still E0403",
                   "namespace Bad; public enum Color { Red, public i32 Code() => 0; } "
                   "public i32 Main() { Color c = Color.Red; return c.Missing(); }", "E0403");
    expectEnumDiag("enum method field access remains E0412",
                   "namespace Bad; public enum Color { Red, public i32 Code() => 0; } "
                   "public i32 Main() { Color c = Color.Red; return c.Code; }", "E0412");

    {
        Diagnostics privateDiags;
        analyzeFiles({
            "namespace Lib; private enum Secret { Alpha, Beta }",
            "namespace App; using Lib; public i32 Main() { Secret s = Secret.Alpha; return 0; }",
        }, privateDiags);
        check(hasCode(privateDiags, "E0413"), "private enum across namespaces should report E0413");
    }
    {
        Diagnostics sameNsDiags;
        analyzeFiles({
            "namespace Lib; private enum Secret { Alpha, Beta }",
            "namespace Lib; public i32 Peer() { Secret s = Secret.Alpha; return s == Secret.Beta ? 0 : 1; }",
            "namespace App; using Lib; public i32 Main() => Peer();",
        }, sameNsDiags);
        checkClean("private enum within same namespace across files", sameNsDiags);
    }
    {
        Diagnostics usingDiags;
        analyzeFiles({
            "namespace Lib; public enum Color { Red, Green = 5 }",
            "namespace App; using Lib; public i32 Main() { Color c = Lib.Color.Green; "
            "return c == Color.Green ? 0 : 1; }",
        }, usingDiags);
        checkClean("using and qualified enum reference across files", usingDiags);
    }
    {
        Diagnostics ambiguousDiags;
        analyzeFiles({
            "namespace A; public enum Color { Red }",
            "namespace C; public enum Color { Blue }",
            "namespace B; using A; using C; public i32 Main() { Color c = A.Color.Red; return 0; }",
        }, ambiguousDiags);
        check(hasCode(ambiguousDiags, "E0332"),
              "ambiguous used enum type should report E0332");
    }
    {
        Diagnostics kindAmbiguousDiags;
        analyzeFiles({
            "namespace A; public struct Color { public i32 X; }",
            "namespace C; public enum Color { Blue }",
            "namespace B; using A; using C; public i32 Main() { Color c = C.Color.Blue; return 0; }",
        }, kindAmbiguousDiags);
        check(hasCode(kindAmbiguousDiags, "E0332"),
              "ambiguous used struct/enum type should report E0332");
    }
    {
        Diagnostics localEnumFunctionDiags;
        analyzeFiles({
            "namespace A; public i32 Color(i32 x) => x;",
            "namespace B; using A; public enum Color { Red } "
            "public i32 Main() { return Color(); }",
        }, localEnumFunctionDiags);
        check(hasCode(localEnumFunctionDiags, "E0416"),
              "local enum should shadow used function and reject enum constructor call");
    }
    {
        Diagnostics localEnumStructDiags;
        analyzeFiles({
            "namespace A; public struct Color { public i32 X; }",
            "namespace B; using A; public enum Color { Red } "
            "public i32 Main() { return Color(1); }",
        }, localEnumStructDiags);
        check(hasCode(localEnumStructDiags, "E0416"),
              "local enum should shadow used struct constructor and reject enum constructor call");
    }
    {
        Diagnostics usedStructEnumPathDiags;
        analyzeFiles({
            "namespace A; public struct Color { public i32 X; }",
            "namespace C; public enum Color { Blue }",
            "namespace B; using A; using C; public i32 Main() { "
            "return Color.Blue == Color.Blue ? 0 : 1; }",
        }, usedStructEnumPathDiags);
        check(hasCode(usedStructEnumPathDiags, "E0332"),
              "enum value path should reject ambiguity with used struct");
    }
    {
        Diagnostics usedFunctionEnumPathDiags;
        analyzeFiles({
            "namespace A; public i32 Color(i32 x) => x;",
            "namespace C; public enum Color { Blue }",
            "namespace B; using A; using C; public i32 Main() { "
            "return Color.Blue == Color.Blue ? 0 : 1; }",
        }, usedFunctionEnumPathDiags);
        check(hasCode(usedFunctionEnumPathDiags, "E0332"),
              "enum value path should reject ambiguity with used function");
    }
    {
        Diagnostics usedCallCollisionDiags;
        analyzeFiles({
            "namespace A; public i32 Color(i32 x) => x;",
            "namespace C; public enum Color { Blue }",
            "namespace B; using A; using C; public i32 Main() { return Color(1); }",
        }, usedCallCollisionDiags);
        check(hasCode(usedCallCollisionDiags, "E0332"),
              "call lookup should reject ambiguity between used function and enum");
    }

    expectEnumDiag("empty enum",
                   "namespace Bad; public enum Empty { } public i32 Main() => 0;", "E0414");
    expectEnumDiag("duplicate discriminant",
                   "namespace Bad; public enum Color { Red, Green = 0 } public i32 Main() => 0;",
                   "E0414");
    expectEnumDiag("discriminant overflow",
                   "namespace Bad; public enum Color { Red = 2147483648 } public i32 Main() => 0;",
                   "E0414");
    expectEnumDiag("discriminant underflow",
                   "namespace Bad; public enum Color { Red = -2147483649 } public i32 Main() => 0;",
                   "E0414");
    expectEnumDiag("implicit discriminant overflow",
                   "namespace Bad; public enum Color { Red = 2147483647, Green } public i32 Main() => 0;",
                   "E0414");
    expectEnumDiag("non-integer discriminant",
                   "namespace Bad; public enum Color { Red = 1.5 } public i32 Main() => 0;", "E0414");
    expectEnumDiag("enum type as value",
                   "namespace Bad; public enum Color { Red } public i32 Main() { "
                   "Color c = Color; return 0; }", "E0416");
    expectEnumDiag("enum constructor call",
                   "namespace Bad; public enum Color { Red } public i32 Main() { "
                   "Color c = Color(0); return 0; }", "E0416");

    expectEnumDiag("enum export parameter",
                   "namespace Bad; public enum Color { Red } "
                   "export public i32 Take(Color c) => 0; public i32 Main() => 0;", "E0393");
    expectEnumDiag("enum export return",
                   "namespace Bad; public enum Color { Red } "
                   "export public Color Get() => Color.Red; public i32 Main() => 0;", "E0391");
    expectEnumDiag("enum extern parameter",
                   "namespace Bad; public enum Color { Red } "
                   "extern(\"libc.so.6\", \"msvcrt.dll\") void Take(Color c); "
                   "public i32 Main() => 0;", "E0385");
    expectEnumDiag("enum extern return",
                   "namespace Bad; public enum Color { Red } "
                   "extern(\"libc.so.6\", \"msvcrt.dll\") Color Get(); "
                   "public i32 Main() => 0;", "E0385");
    expectEnumDiag("enum-field struct export parameter",
                   "namespace Bad; public enum Color { Red } "
                   "public struct Box { public Color C; public i32 N; } "
                   "export public i32 Take(Box b) => b.N; public i32 Main() => 0;", "E0393");
    expectEnumDiag("enum-field struct export return",
                   "namespace Bad; public enum Color { Red } "
                   "public struct Box { public Color C; public i32 N; } "
                   "export public Box Get() => Box(Color.Red, 1); "
                   "public i32 Main() => 0;", "E0391");
    expectEnumDiag("enum-field struct extern parameter",
                   "namespace Bad; public enum Color { Red } "
                   "public struct Box { public Color C; public i32 N; } "
                   "extern(\"libc.so.6\", \"msvcrt.dll\") void Take(Box b); "
                   "public i32 Main() => 0;", "E0385");
    expectEnumDiag("enum-field struct extern return",
                   "namespace Bad; public enum Color { Red } "
                   "public struct Box { public Color C; public i32 N; } "
                   "extern(\"libc.so.6\", \"msvcrt.dll\") Box Get(); "
                   "public i32 Main() => 0;", "E0385");

    expectEnumDiag("cross-enum equality type mismatch",
                   "namespace Bad; public enum Color { Red } public enum Code { Ok } "
                   "public i32 Main() { Color c = Color.Red; Code k = Code.Ok; "
                   "return c == k ? 1 : 0; }", "E0310");
    expectEnumDiag("integer to enum mismatch",
                   "namespace Bad; public enum Color { Red } public i32 Main() { "
                   "Color c = 0; return 0; }", "E0310");
    expectEnumDiag("enum arithmetic rejected",
                   "namespace Bad; public enum Color { Red } "
                   "private void Add(Color a, Color b) { a + b; } public i32 Main() => 0;",
                   "E0311");
    expectEnumDiag("enum ordering rejected",
                   "namespace Bad; public enum Color { Red, Green } "
                   "private i32 Less(Color a, Color b) => a < b ? 1 : 0; "
                   "public i32 Main() => 0;", "E0311");
    expectEnumDiag("enum cast rejected",
                   "namespace Bad; public enum Color { Red } public i32 Main() { "
                   "Color c = Color.Red; i32 n = c as i32; return n; }", "E0315");
    expectFileDiag("private enum across namespaces", {
        "namespace Lib; private enum Secret { Alpha }",
        "namespace App; using Lib; public i32 Main() => Secret.Alpha == Secret.Alpha ? 0 : 1;",
    }, "E0413");

    expectEnumDiag("match non-scalar scrutinee",
                   "namespace Bad; public i32 Main() { f64 x = 1.0; match (x) { else => return 0; } }",
                   "E0420");
    expectEnumDiag("match foreign enum pattern",
                   "namespace Bad; public enum Color { Red } public enum Shape { Circle } "
                   "public i32 Main() { Color c = Color.Red; match (c) { "
                   "Shape.Circle => return 0; else => return 1; } }", "E0421");
    expectEnumDiag("match non-variant pattern",
                   "namespace Bad; public enum Color { Red } public i32 Main() { "
                   "Color c = Color.Red; match (c) { 1 => return 0; else => return 1; } }",
                   "E0440");
    expectEnumDiag("match duplicate pattern",
                   "namespace Bad; public enum Color { Red } public i32 Main() { "
                   "Color c = Color.Red; match (c) { Color.Red => return 0; "
                   "Color.Red => return 1; else => return 2; } }", "E0422");
    expectEnumDiag("match pattern after else",
                   "namespace Bad; public enum Color { Red, Green } public i32 Main() { "
                   "Color c = Color.Red; match (c) { Color.Red => return 0; else => return 1; "
                   "Color.Green => return 2; } }", "E0422");
    {
        Diagnostics diags;
        analyze("namespace Bad; public enum Color { Red, Green, Blue } public i32 Main() { "
                "Color c = Color.Red; match (c) { Color.Red => return 0; } return 1; }", diags);
        const Diagnostic* diag = findDiagnostic(diags, "E0423");
        check(diag != nullptr, "non-exhaustive match should report E0423");
        if (diag) {
            check(diag->message.find("Green") != std::string::npos &&
                  diag->message.find("Blue") != std::string::npos,
                  "non-exhaustive diagnostic lists missing variants");
        }
    }
    expectEnumDiag("match duplicate else",
                   "namespace Bad; public enum Color { Red } public i32 Main() { "
                   "Color c = Color.Red; match (c) { Color.Red => return 0; else => return 1; "
                   "else => return 2; } }", "E0424");
    expectEnumDiag("match else not last",
                   "namespace Bad; public enum Color { Red } public i32 Main() { "
                   "Color c = Color.Red; match (c) { else => return 0; Color.Red => return 1; } }",
                   "E0424");
    expectClean("payload enum declaration",
                "namespace Good; public enum Result { Ok(i32), Err } public i32 Main() => 0;");
    expectClean("payload match binding pattern",
                "namespace Good; public enum Result { Ok(i32), Err } public i32 Main() { "
                "Result r = Result.Ok(1); match (r) { Result.Ok(x) => return x; "
                "Result.Err => return 0; } }");

    // alwaysReturns interactions with match.
    expectClean("exhaustive match without else always returns",
                "namespace Good; public enum Color { Red, Green } public i32 Main() { "
                "Color c = Color.Red; match (c) { Color.Red => return 0; "
                "Color.Green => return 1; } }");
    expectClean("exhaustive match with else always returns",
                "namespace Good; public enum Color { Red, Green } public i32 Main() { "
                "Color c = Color.Red; match (c) { Color.Red => return 0; else => return 1; } }");
    expectClean("match followed by return satisfies alwaysReturns",
                "namespace Good; public enum Color { Red } public i32 Main() { "
                "Color c = Color.Red; match (c) { Color.Red => { } } return 2; }");
    expectCode("match arm without return misses E0340",
               "namespace Bad; public enum Color { Red } private i32 F(Color c) { "
               "match (c) { Color.Red => { i32 n = 1; } else => return 0; } } "
               "public i32 Main() => 0;", "E0340");
    {
        Diagnostics diags;
        analyze("namespace Bad; public enum Color { Red, Green } private i32 F(Color c) { "
                "match (c) { Color.Red => return 0; } } public i32 Main() => 0;", diags);
        check(hasCode(diags, "E0423") && hasCode(diags, "E0340"),
              "non-exhaustive returning match should report E0423 and E0340");
    }

    expectClean("do-while both branches return",
                "namespace Good; private i32 Pick(bool stop) { do { "
                "if (stop) { return 1; } else { return 2; } } while (false); } "
                "public i32 Main() => Pick(true);");
    expectClean("do-while return makes trailing break unreachable",
                "namespace Good; private i32 Pick() { do { return 7; break; } while (false); } "
                "public i32 Main() => Pick();");
    expectClean("do-while return makes trailing continue unreachable",
                "namespace Good; private i32 Pick() { do { return 7; continue; } while (true); } "
                "public i32 Main() => Pick();");
    expectClean("do-while exhaustive returning match body",
                "namespace Good; public enum Color { Red, Green } "
                "private i32 Pick(Color c) { do { match (c) { "
                "Color.Red => return 1; Color.Green => return 2; } } while (false); } "
                "public i32 Main() => Pick(Color.Red);");
    expectClean("do-while conditional break then trailing return",
                "namespace Good; private i32 Pick(bool stop) { do { "
                "if (stop) { break; } } while (false); return 7; } "
                "public i32 Main() => Pick(true);");
    expectClean("do-while conditional continue then trailing return",
                "namespace Good; private i32 Pick(bool stop) { do { "
                "if (stop) { continue; } } while (false); return 7; } "
                "public i32 Main() => Pick(true);");
    expectClean("nested do-while break stays inside inner loop",
                "namespace Good; private i32 Pick(bool stop) { do { "
                "do { if (stop) { break; } } while (false); return 7; } while (false); } "
                "public i32 Main() => Pick(true);");
    expectClean("nested while break then outer do-while return",
                "namespace Good; private i32 Pick(bool stop) { do { "
                "while (stop) { break; } return 7; } while (false); } "
                "public i32 Main() => Pick(true);");
    expectClean("nested for break then outer do-while return",
                "namespace Good; private i32 Pick(bool stop) { do { "
                "for (; stop;) { break; } return 7; } while (false); } "
                "public i32 Main() => Pick(true);");
    expectClean("generic do-while returning body",
                "namespace Good; private i32 Pick<T>(T unused, bool stop) { do { "
                "if (stop) { return 1; } return 2; } while (false); } "
                "public i32 Main() => Pick::<i32>(0, true);");
    expectClean("method do-while returning body",
                "namespace Good; public struct Box { public i32 Value; "
                "public i32 Pick(bool stop) { do { "
                "if (stop) { return Value; } return Value + 1; } while (false); } } "
                "public i32 Main() { Box b = Box(1); return b.Pick(true); }");

    expectCode("do-while conditional break before return misses E0340",
               "namespace Bad; public i32 Pick(bool stop) { do { "
               "if (stop) { break; } return 7; } while (true); } "
               "public i32 Main() { return Pick(true); }", "E0340");
    expectCode("do-while conditional continue before return misses E0340",
               "namespace Bad; public i32 Pick(bool stop) { do { "
               "if (stop) { continue; } return 7; } while (false); } "
               "public i32 Main() { return Pick(true); }", "E0340");
    expectCode("do-while nested conditional break before return misses E0340",
               "namespace Bad; public i32 Pick(bool first, bool second) { do { "
               "if (first) { if (second) { break; } } return 7; } while (false); } "
               "public i32 Main() { return Pick(true, true); }", "E0340");
    expectCode("do-while continue with literal true misses E0340",
               "namespace Bad; private i32 Pick(bool stop) { do { "
               "if (stop) { continue; } return 7; } while (true); } "
               "public i32 Main() => Pick(false);", "E0340");
    expectCode("do-while conditional return misses E0340",
               "namespace Bad; private i32 Pick(bool stop) { do { "
               "if (stop) { return 7; } } while (false); } public i32 Main() => Pick(true);",
               "E0340");
    expectCode("do-while unreachable return after break misses E0340",
               "namespace Bad; private i32 Pick() { do { break; return 7; } while (false); } "
               "public i32 Main() => Pick();", "E0340");
    expectCode("do-while unreachable return after continue misses E0340",
               "namespace Bad; private i32 Pick() { do { continue; return 7; } while (false); } "
               "public i32 Main() => Pick();", "E0340");
    expectCode("do-while match break arm misses E0340",
               "namespace Bad; public enum Color { Red, Green } "
               "private i32 Pick(Color c) { do { match (c) { "
               "Color.Red => break; else => return 1; } } while (false); } "
               "public i32 Main() => Pick(Color.Red);", "E0340");
    expectCode("do-while body with partial loop return misses E0340",
               "namespace Bad; private i32 Pick(bool stop) { do { "
               "while (stop) { return 1; } } while (false); } "
               "public i32 Main() => Pick(true);", "E0340");
    expectCode("do-while nested loop unreachable return after break misses E0340",
               "namespace Bad; private i32 Pick(bool stop) { do { "
               "while (stop) { break; return 1; } } while (false); } "
               "public i32 Main() => Pick(true);", "E0340");
    expectCode("while true returning loop still misses E0340",
               "namespace Bad; private i32 Pick() { while (true) { return 7; } } "
               "public i32 Main() => Pick();", "E0340");
    expectCode("for returning loop still misses E0340",
               "namespace Bad; private i32 Pick() { for (;;) { return 7; } } "
               "public i32 Main() => Pick();", "E0340");
    expectCode("generic do-while break before return misses E0340",
               "namespace Bad; private i32 Pick<T>(T unused, bool stop) { do { "
               "if (stop) { break; } return 2; } while (true); } "
               "public i32 Main() => Pick::<i32>(0, true);", "E0340");
    expectCode("method do-while break before return misses E0340",
               "namespace Bad; public struct Box { public i32 Value; "
               "public i32 Pick(bool stop) { do { if (stop) { break; } return Value; } while (true); } } "
               "public i32 Main() { Box b = Box(1); return b.Pick(true); }", "E0340");
    {
        Diagnostics diags;
        analyze("namespace Bad; public i32 Pick(bool stop) { do { "
                "if (stop) { break; } return 7; } while (true); } "
                "public i32 Main() { return Pick(true); }", diags);
        const Diagnostic* diag = findDiagnostic(diags, "E0340");
        check(diag != nullptr &&
                  diag->message == "not all control paths return a value in 'Pick'",
              "do-while break missing return keeps exact E0340 message");
    }

    return failures == 0 ? 0 : 1;
}
