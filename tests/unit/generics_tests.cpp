#include "codegen/abi.h"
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
        for (auto& def : part.structTemplates) program.structTemplates.push_back(std::move(def));
        for (auto& def : part.enumTemplates) program.enumTemplates.push_back(std::move(def));
        for (auto& fn : part.functionTemplates) program.functionTemplates.push_back(std::move(fn));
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

bool hasMessageContaining(const Diagnostics& diags, std::string_view text) {
    for (const auto& d : diags.items()) {
        if (d.message.find(text) != std::string::npos) return true;
    }
    return false;
}

void expectClean(const std::string& label, const std::string& source) {
    Diagnostics diags;
    analyze(source, diags);
    check(!diags.hasErrors(), label + " should analyze cleanly");
    if (diags.hasErrors()) {
        for (const auto& d : diags.items()) {
            std::cerr << "  " << d.code << ": " << d.message << '\n';
        }
    }
}

void expectCode(const std::string& label, const std::string& source, std::string_view code) {
    Diagnostics diags;
    analyze(source, diags);
    check(hasCode(diags, code), label + " should report " + std::string(code));
}

void expectFileCode(const std::string& label, std::initializer_list<std::string_view> files,
                    std::string_view code) {
    Diagnostics diags;
    analyzeFiles(files, diags);
    check(hasCode(diags, code), label + " should report " + std::string(code));
}

void expectFileClean(const std::string& label, std::initializer_list<std::string_view> files) {
    Diagnostics diags;
    analyzeFiles(files, diags);
    check(!diags.hasErrors(), label + " should analyze cleanly");
    if (diags.hasErrors()) {
        for (const auto& d : diags.items()) {
            std::cerr << "  " << d.code << ": " << d.message << '\n';
        }
    }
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

const StructDef* templateStruct(const Program& program, std::string_view name) {
    for (const auto& up : program.structTemplates) {
        if (up && up->name == name) return up.get();
    }
    return nullptr;
}

int countGenericStructClones(const Program& program) {
    int count = 0;
    for (const auto& up : program.structs) {
        if (up && up->templateOrigin >= 0) ++count;
    }
    return count;
}

Type concreteType(const StructDef& def) {
    Type type = Type::structType(def.id, def.name);
    type.typeArgs = def.typeArgs;
    type.hasExplicitTypeArgs = true;
    return type;
}

const Function* concreteFunction(const Program& program, std::string_view name,
                                 std::initializer_list<std::string_view> args) {
    for (const auto& up : program.functions) {
        if (!up || up->name != name || up->isMethod || up->templateOrigin < 0 ||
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

int countFreeClones(const Program& program, std::string_view name,
                    std::initializer_list<std::string_view> args) {
    int count = 0;
    for (const auto& up : program.functions) {
        if (!up || up->name != name || up->isMethod || up->templateOrigin < 0 ||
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
        if (match) ++count;
    }
    return count;
}

const Function* methodClone(const Program& program, int ownerId, std::string_view name) {
    for (const auto& up : program.functions) {
        if (up && up->isMethod && up->ownerId == ownerId && up->name == name) return up.get();
    }
    return nullptr;
}

int countMethodClones(const Program& program, int ownerId, std::string_view name) {
    int count = 0;
    for (const auto& up : program.functions) {
        if (up && up->isMethod && up->ownerId == ownerId && up->name == name) ++count;
    }
    return count;
}

const Function* functionByLinkName(const Program& program, std::string_view linkName) {
    for (const auto& up : program.functions) {
        if (up && up->linkName() == linkName) return up.get();
    }
    return nullptr;
}

const StructField* fieldNamed(const StructDef& def, std::string_view name) {
    for (const auto& f : def.fields) {
        if (f.name == name) return &f;
    }
    return nullptr;
}

void checkFieldOffset(const StructDef& def, std::string_view name, std::uint32_t offset,
                      const std::string& label) {
    const StructField* field = fieldNamed(def, name);
    check(field != nullptr, label + " missing field " + std::string(name));
    if (field) checkEq(field->offset, offset, label + " field " + std::string(name) + " offset");
}

std::string className(abi::SysVClass cls) {
    switch (cls) {
        case abi::SysVClass::NoClass: return "NoClass";
        case abi::SysVClass::Integer: return "Integer";
        case abi::SysVClass::Sse: return "Sse";
        case abi::SysVClass::Memory: return "Memory";
    }
    return "Unknown";
}

void checkSysV(const abi::SysVClassification& actual, const std::string& label,
               std::uint32_t size, bool memory, std::initializer_list<abi::SysVClass> chunks,
               unsigned integerCount, unsigned sseCount) {
    checkEq(actual.size, size, label + " size");
    check(actual.memory == memory, label + " memory");
    check(actual.inMemory() == memory, label + " inMemory");
    check(actual.inRegisters() == !memory, label + " inRegisters");
    checkEq(actual.chunks.size(), chunks.size(), label + " chunk count");
    std::size_t index = 0;
    for (abi::SysVClass expected : chunks) {
        if (index < actual.chunks.size() && actual.chunks[index] != expected) {
            check(false, label + " chunk " + std::to_string(index) + " expected " +
                             className(expected) + ", got " + className(actual.chunks[index]));
        }
        ++index;
    }
    checkEq(actual.integerCount, integerCount, label + " integerCount");
    checkEq(actual.sseCount, sseCount, label + " sseCount");
}

void expectSysV(const Program& program, const StructDef* def, std::uint32_t size, bool memory,
                std::initializer_list<abi::SysVClass> chunks, unsigned integerCount,
                unsigned sseCount) {
    const std::string label = def ? def->name + "<...>" : "<missing>";
    check(def != nullptr, label + " missing concrete struct");
    if (!def) return;
    checkEq(def->size, size, label + " declared size");
    checkSysV(abi::classifySysVAggregate(*def, program), label + " struct overload", size, memory,
              chunks, integerCount, sseCount);
    checkSysV(abi::classifySysV(*def, program), label + " classifySysV(struct)", size, memory,
              chunks, integerCount, sseCount);
    const Type type = concreteType(*def);
    checkSysV(abi::classifySysVAggregate(type, program), label + " Type overload", size, memory,
              chunks, integerCount, sseCount);
    checkSysV(abi::classifySysV(type, program), label + " classifySysV(Type)", size, memory,
              chunks, integerCount, sseCount);
}

void checkWindows(const abi::WindowsClassification& actual, const std::string& label,
                  std::uint32_t size) {
    const bool direct = abi::windowsDirectAggregateSize(size);
    checkEq(actual.size, size, label + " size");
    check(actual.direct == direct, label + " direct");
    check(actual.byReference == !direct, label + " byReference");
    check(actual.sret == !direct, label + " sret");
}

void expectWindows(const Program& program, const StructDef* def, std::uint32_t size) {
    const std::string label = def ? def->name + "<...>" : "<missing>";
    check(def != nullptr, label + " missing concrete struct");
    if (!def) return;
    checkEq(def->size, size, label + " declared Windows size");
    checkWindows(abi::classifyWindowsAggregate(*def, program), label + " struct overload", size);
    checkWindows(abi::classifyWindows(*def, program), label + " classifyWindows(struct)", size);
    const Type type = concreteType(*def);
    checkWindows(abi::classifyWindowsAggregate(type, program), label + " Type overload", size);
    checkWindows(abi::classifyWindows(type, program), label + " classifyWindows(Type)", size);
}

const Expr* stmtExpr(const Stmt& block, std::size_t index) {
    if (index >= block.stmts.size() || !block.stmts[index]) return nullptr;
    const Stmt& stmt = *block.stmts[index];
    if (stmt.expr) return stmt.expr.get();
    return nullptr;
}

void testLexerAndParser() {
    {
        Diagnostics diags;
        Lexer lexer("a >> b ::< c", diags);
        const auto tokens = lexer.lex();
        check(tokens.size() >= 6, "lexer produces tokens for shift and turbofish prefix");
        if (tokens.size() >= 6) {
            check(tokens[0].kind == TokenKind::Identifier, "lexer a identifier");
            check(tokens[1].kind == TokenKind::GtGt, "lexer >> stays GtGt");
            check(tokens[2].kind == TokenKind::Identifier, "lexer b identifier");
            check(tokens[3].kind == TokenKind::ColonColon, "lexer :: longest match");
            check(tokens[4].kind == TokenKind::Lt, "lexer < after ::");
            check(tokens[5].kind == TokenKind::Identifier, "lexer c identifier");
        }
        check(!diags.hasErrors(), "lexer shift/turbofish source has no errors");
    }

    const std::string declSource = R"(
namespace P;
public struct Box<T> {
    public T Value;
    public T Get() => Value;
    public mut void Set(T v) { Value = v; }
}
public struct Pair<A, B> { public A First; public B Second; }
public T Identity<T>(T value) => value;
public struct Holder { public Box<Box<i32>> Nested; }
public struct Q { public Helpers.Pair<Box<i64>, str> P; }
)";
    Diagnostics declDiags;
    Lexer declLexer(declSource, declDiags);
    Parser declParser(declLexer.lex(), declDiags);
    Program decls = declParser.parse();
    check(!declDiags.hasErrors(), "generic declaration source should parse cleanly");
    checkEq(decls.structTemplates.size(), 2, "two struct templates");
    checkEq(decls.functionTemplates.size(), 1, "one function template");
    checkEq(decls.structs.size(), 2, "two concrete structs");
    checkEq(decls.functions.size(), 0, "no concrete functions from template methods");

    const StructDef* boxTmpl = templateStruct(decls, "Box");
    const StructDef* pairTmpl = templateStruct(decls, "Pair");
    check(boxTmpl != nullptr && pairTmpl != nullptr, "Box and Pair templates present");
    if (boxTmpl) {
        checkEq(boxTmpl->typeParams.size(), 1, "Box type param count");
        if (!boxTmpl->typeParams.empty()) check(boxTmpl->typeParams[0].name == "T", "Box param T");
        checkEq(boxTmpl->fields.size(), 1, "Box field count");
        if (!boxTmpl->fields.empty()) {
            check(boxTmpl->fields[0].name == "Value", "Box field name");
            check(boxTmpl->fields[0].type == Type::typeParam("T"), "Box field type param T");
        }
        checkEq(boxTmpl->methods.size(), 2, "Box methods retained on template");
        if (boxTmpl->methods.size() == 2) {
            const Function& get = *boxTmpl->methods[0];
            const Function& set = *boxTmpl->methods[1];
            check(get.name == "Get" && get.isMethod, "Box.Get method template");
            check(get.ownerName == "Box", "Box.Get ownerName");
            check(get.returnType == Type::typeParam("T"), "Box.Get return T");
            check(get.params.size() == 1 && get.params[0].name == "this", "Box.Get receiver");
            check(set.name == "Set" && set.mutatesReceiver, "Box.Set mut receiver");
            check(set.typeParams.empty(), "method own type params empty");
            check(set.params.size() == 2 && set.params[1].type == Type::typeParam("T"),
                  "Box.Set param T");
            if (!set.params.empty()) {
                check(set.params[0].type.name == "Box", "Box.Set receiver owner name");
                checkEq(set.params[0].type.typeArgs.size(), 1, "receiver type arg count");
            }
        }
    }
    if (pairTmpl) {
        checkEq(pairTmpl->typeParams.size(), 2, "Pair type param count");
        if (pairTmpl->typeParams.size() == 2) {
            check(pairTmpl->typeParams[0].name == "A" && pairTmpl->typeParams[1].name == "B",
                  "Pair params A B");
        }
        checkEq(pairTmpl->fields.size(), 2, "Pair field count");
    }
    check(decls.functionTemplates.size() == 1 && decls.functionTemplates[0]->name == "Identity",
          "Identity template stored separately");
    if (decls.functionTemplates.size() == 1) {
        const Function& identity = *decls.functionTemplates[0];
        checkEq(identity.typeParams.size(), 1, "Identity type param count");
        check(identity.returnType == Type::typeParam("T"), "Identity return T");
        check(identity.params.size() == 1 && identity.params[0].type == Type::typeParam("T"),
              "Identity param T");
    }
    const StructDef* holder = nullptr;
    const StructDef* qdef = nullptr;
    for (const auto& up : decls.structs) {
        if (up->name == "Holder") holder = up.get();
        if (up->name == "Q") qdef = up.get();
    }
    check(holder != nullptr && qdef != nullptr, "Holder and Q concrete structs present");
    if (holder && !holder->fields.empty()) {
        const Type& nested = holder->fields[0].type;
        check(nested.name == "Box" && nested.hasExplicitTypeArgs, "Holder nested Box type args");
        checkEq(nested.typeArgs.size(), 1, "Holder nested arg count");
        if (nested.typeArgs.size() == 1) {
            check(nested.typeArgs[0].name == "Box", "Holder nested inner Box");
            check(nested.typeArgs[0].typeArgs.size() == 1 &&
                  nested.typeArgs[0].typeArgs[0] == Type::I32,
                  "Holder nested Box<i32> from GtGt split");
        }
    }
    if (qdef && !qdef->fields.empty()) {
        const Type& qualified = qdef->fields[0].type;
        check(qualified.name == "Helpers.Pair", "Q qualified type name");
        checkEq(qualified.typeArgs.size(), 2, "Q qualified arg count");
        if (qualified.typeArgs.size() == 2) {
            check(qualified.typeArgs[0].name == "Box" &&
                  qualified.typeArgs[0].typeArgs.size() == 1 &&
                  qualified.typeArgs[0].typeArgs[0] == Type::I64,
                  "Q qualified Box<i64> arg");
            check(qualified.typeArgs[1] == Type::Str, "Q qualified str arg");
        }
    }

    const std::string exprSource = R"(
namespace P;
public i32 F(i32 a, i32 b, i32 c) {
    Identity::<i32>(42);
    Box::<i32>(41);
    Helpers.Box::<i32>(41);
    Foo::<Bar<i32>>();
    i32 shifted = a >> b;
    bool cmp = a < b;
    bool chain = a < b > c;
    return 0;
}
)";
    Diagnostics exprDiags;
    Lexer exprLexer(exprSource, exprDiags);
    Parser exprParser(exprLexer.lex(), exprDiags);
    Program exprs = exprParser.parse();
    check(!exprDiags.hasErrors(), "generic expression source should parse cleanly");
    const Function* f = nullptr;
    for (const auto& up : exprs.functions) {
        if (up->name == "F") f = up.get();
    }
    check(f != nullptr && f->body != nullptr, "F function parsed");
    if (f && f->body) {
        checkEq(f->body->stmts.size(), 8, "F statement count");
        const Expr* call = stmtExpr(*f->body, 0);
        check(call && call->kind == Expr::Kind::Call && call->name == "Identity" &&
              call->hasExplicitTypeArgs && call->typeArgs.size() == 1 &&
              call->typeArgs[0] == Type::I32,
              "turbofish function call AST");
        const Expr* ctor = stmtExpr(*f->body, 1);
        check(ctor && ctor->kind == Expr::Kind::Call && ctor->name == "Box" &&
              ctor->hasExplicitTypeArgs && ctor->typeArgs.size() == 1 &&
              ctor->typeArgs[0] == Type::I32,
              "turbofish constructor call AST");
        const Expr* qualified = stmtExpr(*f->body, 2);
        check(qualified && qualified->kind == Expr::Kind::MethodCall &&
              qualified->name == "Box" && qualified->hasExplicitTypeArgs &&
              qualified->typeArgs.size() == 1 && qualified->typeArgs[0] == Type::I32 &&
              qualified->a && qualified->a->kind == Expr::Kind::Var &&
              qualified->a->name == "Helpers",
              "qualified turbofish constructor AST");
        const Expr* nestedCall = stmtExpr(*f->body, 3);
        check(nestedCall && nestedCall->kind == Expr::Kind::Call &&
              nestedCall->name == "Foo" && nestedCall->hasExplicitTypeArgs &&
              nestedCall->typeArgs.size() == 1 && nestedCall->typeArgs[0].name == "Bar" &&
              nestedCall->typeArgs[0].hasExplicitTypeArgs &&
              nestedCall->typeArgs[0].typeArgs.size() == 1 &&
              nestedCall->typeArgs[0].typeArgs[0] == Type::I32,
              "nested turbofish Foo::<Bar<i32>> split AST");
        const Expr* shift = stmtExpr(*f->body, 4);
        check(shift && shift->kind == Expr::Kind::Binary && shift->op == TokenKind::GtGt,
              ">> expression stays shift");
        const Expr* cmp = stmtExpr(*f->body, 5);
        check(cmp && cmp->kind == Expr::Kind::Binary && cmp->op == TokenKind::Lt,
              "< expression stays comparison");
        const Expr* chain = stmtExpr(*f->body, 6);
        check(chain && chain->kind == Expr::Kind::Binary && chain->op == TokenKind::Gt &&
              chain->a && chain->a->kind == Expr::Kind::Binary &&
              chain->a->op == TokenKind::Lt,
              "chained comparison keeps comparison parse");
    }

    Diagnostics malformedDiags;
    analyze("namespace Bad; public struct Box<T U> { public T Value; } public i32 Main() => 0;",
            malformedDiags);
    check(hasCode(malformedDiags, "E0501"), "malformed type parameter separator reports E0501");
}

void testSubstitutionLayoutAndMethods() {
    const std::string source = R"(
namespace G;
using std;

public struct Box<T> {
    public T Value;
    public T Get() => Value;
    public mut void Set(T v) { Value = v; }
    public i32 Fact(i32 n) => n <= 1 ? 1 : n * this.Fact(n - 1);
}
public struct Pair<A, B> {
    public A First;
    public B Second;
    public A FirstRec() => First;
}
public struct Mixed<T> {
    public bool Flag;
    public T Value;
    public bool Tail;
}
public struct Nested<T> {
    public Pair<T, i32> P;
    public bool Flag;
}
public T Id<T>(T x) => x;

public i32 Main() {
    mut Box<i32> a = Box::<i32>(1);
    Box<i32> b = Box(2);
    Box<i64> w = Box::<i64>(3 as i64);
    Box<Box<i32>> n = Box::<Box<i32>>(Box::<i32>(4));
    Pair<i32, str> p = Pair(5, "x");
    Mixed<i32> mi = Mixed(true, 6, false);
    Mixed<i64> ml = Mixed::<i64>(false, 7 as i64, true);
    Nested<f64> nf = Nested::<f64>(Pair::<f64, i32>(1.5, 8), true);
    a.Set(Id::<i32>(9));
    i32 r = a.Get() + b.Get() + (w.Get() as i32) + n.Value.Get() +
            p.FirstRec() + mi.Value + (ml.Value as i32) + Id(10) +
            Id::<i32>(11) + a.Fact(3);
    return r;
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "substitution/layout/method source should analyze cleanly");
    if (diags.hasErrors()) {
        for (const auto& d : diags.items()) std::cerr << "  " << d.code << ": " << d.message << '\n';
        return;
    }

    checkEq(program.structTemplates.size(), 4, "four struct templates retained separately");
    checkEq(countGenericStructClones(program), 8, "one cached clone per concrete struct instance");

    const StructDef* box32 = concreteStruct(program, "Box", {"i32"});
    const StructDef* box64 = concreteStruct(program, "Box", {"i64"});
    const StructDef* boxBox = concreteStruct(program, "Box", {"Box<i32>"});
    const StructDef* pairIS = concreteStruct(program, "Pair", {"i32", "str"});
    const StructDef* pairFI = concreteStruct(program, "Pair", {"f64", "i32"});
    const StructDef* mixed32 = concreteStruct(program, "Mixed", {"i32"});
    const StructDef* mixed64 = concreteStruct(program, "Mixed", {"i64"});
    const StructDef* nestedF64 = concreteStruct(program, "Nested", {"f64"});
    check(box32 && box64 && boxBox && pairIS && pairFI && mixed32 && mixed64 && nestedF64,
          "all expected concrete instances present");
    if (!(box32 && box64 && boxBox && pairIS && pairFI && mixed32 && mixed64 && nestedF64)) return;

    checkEq(static_cast<std::uint64_t>(box32->templateOrigin), 0, "Box<i32> template origin");
    checkEq(box32->typeArgs.size(), 1, "Box<i32> type args");
    if (!box32->typeArgs.empty()) check(box32->typeArgs[0] == Type::I32, "Box<i32> arg i32");
    checkEq(box32->fields.size(), 1, "Box<i32> field count");
    if (!box32->fields.empty()) {
        check(box32->fields[0].type == Type::I32, "Box<i32>.Value substituted i32");
        check(typeName(box32->fields[0].type) == "i32", "Box<i32> field type name");
    }
    checkEq(box64->fields.size(), 1, "Box<i64> field count");
    if (!box64->fields.empty()) check(box64->fields[0].type == Type::I64, "Box<i64> field i64");
    check(boxBox->fields.size() == 1 && boxBox->fields[0].type.structId == box32->id &&
          typeName(boxBox->fields[0].type) == "Box<i32>",
          "Box<Box<i32>> nested field points at inner cached clone");
    check(box32->id != box64->id, "Box<i32> and Box<i64> have distinct struct ids");
    const Type tBox32 = concreteType(*box32);
    const Type tBox64 = concreteType(*box64);
    check(tBox32 != tBox64, "Box<i32> and Box<i64> are distinct types");
    check(typeName(tBox32) == "Box<i32>" && typeName(tBox64) == "Box<i64>",
          "concrete type display names");
    check(tBox32 == concreteType(*box32), "cache returns identical concrete type");

    check(pairIS->fields.size() == 2 && pairIS->fields[0].type == Type::I32 &&
          pairIS->fields[1].type == Type::Str, "Pair<i32, str> substitution");
    check(pairFI->fields.size() == 2 && pairFI->fields[0].type == Type::F64 &&
          pairFI->fields[1].type == Type::I32, "Pair<f64, i32> substitution");

    checkEq(mixed32->size, 12, "Mixed<i32> size");
    checkEq(mixed32->align, 4, "Mixed<i32> align");
    checkFieldOffset(*mixed32, "Flag", 0, "Mixed<i32>");
    checkFieldOffset(*mixed32, "Value", 4, "Mixed<i32>");
    checkFieldOffset(*mixed32, "Tail", 8, "Mixed<i32>");
    checkEq(mixed64->size, 24, "Mixed<i64> size");
    checkEq(mixed64->align, 8, "Mixed<i64> align");
    checkFieldOffset(*mixed64, "Flag", 0, "Mixed<i64>");
    checkFieldOffset(*mixed64, "Value", 8, "Mixed<i64>");
    checkFieldOffset(*mixed64, "Tail", 16, "Mixed<i64>");
    checkEq(pairFI->size, 16, "Pair<f64, i32> size");
    checkEq(pairFI->align, 8, "Pair<f64, i32> align");
    checkFieldOffset(*pairFI, "First", 0, "Pair<f64, i32>");
    checkFieldOffset(*pairFI, "Second", 8, "Pair<f64, i32>");
    checkEq(nestedF64->size, 24, "Nested<f64> size");
    checkEq(nestedF64->align, 8, "Nested<f64> align");
    checkFieldOffset(*nestedF64, "P", 0, "Nested<f64>");
    checkFieldOffset(*nestedF64, "Flag", 16, "Nested<f64>");
    check(nestedF64->fields.size() == 2 && nestedF64->fields[0].type.structId == pairFI->id,
          "Nested<f64>.P points at cached Pair<f64, i32>");
    checkEq(boxBox->size, 4, "Box<Box<i32>> size");
    checkEq(boxBox->align, 4, "Box<Box<i32>> align");

    checkEq(countFreeClones(program, "Id", {"i32"}), 1, "Id<i32> cached once");
    const Function* id32 = concreteFunction(program, "Id", {"i32"});
    check(id32 != nullptr, "Id<i32> clone present");
    if (id32) {
        checkEq(static_cast<std::uint64_t>(id32->templateOrigin), 0, "Id clone templateOrigin");
        check(id32->typeArgs.size() == 1 && id32->typeArgs[0] == Type::I32, "Id clone typeArgs");
        check(id32->returnType == Type::I32, "Id clone return substituted");
        check(id32->params.size() == 1 && id32->params[0].type == Type::I32,
              "Id clone param substituted");
        check(id32->linkName() == "G.Id$g1$I", "Id<i32> mangled link name");
        check(id32->hasExplicitLinkName(), "Id clone has explicit link name");
    }
    check(concreteFunction(program, "Id", {"i64"}) == nullptr, "unused Id<i64> absent");

    checkEq(countMethodClones(program, box32->id, "Get"), 1, "Box<i32>.Get cached once");
    checkEq(countMethodClones(program, box32->id, "Set"), 1, "Box<i32>.Set cached once");
    checkEq(countMethodClones(program, box32->id, "Fact"), 1, "Box<i32>.Fact cached once");
    checkEq(countMethodClones(program, box64->id, "Get"), 1, "Box<i64>.Get cached once");
    check(methodClone(program, box64->id, "Set") == nullptr, "unused Box<i64>.Set absent");
    checkEq(countMethodClones(program, pairIS->id, "FirstRec"), 1,
            "Pair<i32, str>.FirstRec cached once");
    check(methodClone(program, pairFI->id, "FirstRec") == nullptr,
          "unused Pair<f64, i32>.FirstRec absent");

    const Function* get32 = methodClone(program, box32->id, "Get");
    const Function* set32 = methodClone(program, box32->id, "Set");
    const Function* fact32 = methodClone(program, box32->id, "Fact");
    const Function* get64 = methodClone(program, box64->id, "Get");
    const Function* firstRec = methodClone(program, pairIS->id, "FirstRec");
    check(get32 && set32 && fact32 && get64 && firstRec, "method clones present");
    if (get32) {
        check(get32->isMethod && !get32->mutatesReceiver, "Get clone metadata");
        check(get32->templateOrigin == box32->templateOrigin, "Get templateOrigin");
        check(get32->ownerId == box32->id && get32->ownerName == "Box", "Get owner metadata");
        check(get32->ownerTemplateIndex == box32->templateOrigin, "Get ownerTemplateIndex");
        check(get32->typeArgs.size() == 1 && get32->typeArgs[0] == Type::I32,
              "Get clone concrete typeArgs");
        check(get32->linkName() == "G.Box$g1$I$Get", "Get<i32> link name");
        check(get32->returnType == Type::I32, "Get<i32> return substituted");
        check(get32->params.size() == 1 && get32->params[0].name == "this" &&
              get32->params[0].mode == Mode::In &&
              get32->params[0].type.structId == box32->id &&
              get32->params[0].type.typeArgs.size() == 1 &&
              get32->params[0].type.typeArgs[0] == Type::I32,
              "Get<i32> hidden receiver substituted");
        check(get32->body && get32->body->stmts.size() == 1 &&
              get32->body->stmts[0]->kind == Stmt::Kind::Return &&
              get32->body->stmts[0]->expr &&
              get32->body->stmts[0]->expr->kind == Expr::Kind::Member &&
              get32->body->stmts[0]->expr->name == "Value" &&
              get32->body->stmts[0]->expr->a &&
              get32->body->stmts[0]->expr->a->name == "this",
              "Get<i32> implicit field rewritten to this.Value");
    }
    if (set32) {
        check(set32->mutatesReceiver, "Set mutatesReceiver preserved");
        check(set32->linkName() == "G.Box$g1$I$Set", "Set<i32> link name");
        check(set32->returnType == Type::Void, "Set<i32> return void");
        check(set32->params.size() == 2 && set32->params[0].mode == Mode::Ref &&
              set32->params[1].type == Type::I32,
              "Set<i32> receiver ref and param substituted");
    }
    if (fact32) check(fact32->linkName() == "G.Box$g1$I$Fact", "Fact<i32> link name");
    if (get64) {
        check(get64->linkName() == "G.Box$g1$L$Get", "Get<i64> link name");
        check(get64->ownerId == box64->id, "Get<i64> owner id");
        check(get64->params.size() == 1 &&
              get64->params[0].type.structId == box64->id &&
              get64->params[0].type.typeArgs.size() == 1 &&
              get64->params[0].type.typeArgs[0] == Type::I64,
              "Get<i64> receiver substituted");
    }
    if (firstRec) {
        check(firstRec->linkName() == "G.Pair$g2$IS$FirstRec",
              "Pair<i32, str>.FirstRec link name");
    }
    check(get32 && get64 && get32->linkName() != get64->linkName(),
          "instantiations of same method have distinct link names");
}

void testInferenceAndDiagnostics() {
    const std::string inferenceSource = R"(
namespace I;
public struct Box<T> { public T Value; }
public struct Pair<A, B> { public A First; public B Second; }
public T Id<T>(T x) => x;
public T Unbox<T>(Box<T> b) => b.Value;
public T Deep<T>(Box<Box<Box<T>>> b) => b.Value.Value.Value;
public Pair<A, B> MakePair<A, B>(A a, B b) => Pair(a, b);
public i32 Main() {
    i32 a = Id(42);
    f64 f = Id(1.5);
    i64 w = Id::<i64>(42);
    Box<i32> b = Box(1);
    i32 v = Unbox(b);
    Box<Box<Box<i32>>> d = Box(Box(Box(2)));
    i32 dv = Deep(d);
    Pair<i32, str> p = MakePair(3, "x");
    return a + v + dv + (w as i32) + p.First + (f as i32);
}
)";
    Diagnostics inferenceDiags;
    Program inferred = analyze(inferenceSource, inferenceDiags);
    check(!inferenceDiags.hasErrors(), "inference source should analyze cleanly");
    if (!inferenceDiags.hasErrors()) {
        checkEq(countFreeClones(inferred, "Id", {"i32"}), 1, "Id(42) introspected as i32");
        checkEq(countFreeClones(inferred, "Id", {"f64"}), 1, "Id(1.5) introspected as f64");
        checkEq(countFreeClones(inferred, "Id", {"i64"}), 1, "Id::<i64>(42) explicit clone");
        checkEq(countFreeClones(inferred, "Unbox", {"i32"}), 1,
                "Unbox(Box<i32>) inference through nested pattern");
        checkEq(countFreeClones(inferred, "Deep", {"i32"}), 1,
                "Deep(Box<Box<Box<i32>>>) inference through nested pattern");
        checkEq(countFreeClones(inferred, "MakePair", {"i32", "str"}), 1,
                "MakePair independent bindings");
        check(concreteStruct(inferred, "Box", {"i32"}) != nullptr, "Box<i32> inferred");
        check(concreteStruct(inferred, "Box", {"Box<i32>"}) != nullptr,
              "Box<Box<i32>> inferred nested");
        check(concreteStruct(inferred, "Box", {"Box<Box<i32>>"}) != nullptr,
              "Box<Box<Box<i32>>> inferred nested");
        const Function* id64 = concreteFunction(inferred, "Id", {"i64"});
        check(id64 && id64->returnType == Type::I64 && id64->params.size() == 1 &&
              id64->params[0].type == Type::I64,
              "Id<i64>(42) literal adapted to explicit i64");
    }

    const std::string bodyError = R"(
namespace Bad;
public struct Point { public i32 X; }
public T AddOne<T>(T x) => x + 1;
public i32 Main() {
    Point p = Point(1);
    Point y = AddOne::<Point>(p);
    return y.X;
}
)";
    Diagnostics bodyDiags;
    analyze(bodyError, bodyDiags);
    check(hasCode(bodyDiags, "E0311"), "generic body invalid operator reports E0311");
    check(hasMessageContaining(bodyDiags, "in generic instantiation 'AddOne<Point>'"),
          "generic body diagnostic includes instantiation context");

    expectCode("duplicate type parameter", "namespace B; public T F<T, T>(T x) => x; public i32 Main() => 0;", "E0501");
    expectCode("builtin type parameter", "namespace B; public T F<i32>(i32 x) => x; public i32 Main() => 0;", "E0501");
    expectCode("self-named type parameter", "namespace B; public T F<F>(F x) => x; public i32 Main() => 0;", "E0501");
    expectCode("missing struct type args",
               "namespace B; public struct Box<T> { public T V; } public i32 Main() { Box b = Box::<i32>(1); return 0; }",
               "E0502");
    expectCode("wrong function type arg arity",
               "namespace B; public T F<T>(T x) => x; public i32 Main() { return F::<i32, i64>(1); }",
               "E0502");
    expectCode("unexpected type args on non-generic function",
               "namespace B; public i32 F(i32 x) => x; public i32 Main() { return F::<i32>(1); }",
               "E0502");
    expectCode("void explicit type arg",
               "namespace B; public T F<T>(T x) => x; public i32 Main() { return F::<void>(1); }",
               "E0503");
    expectCode("buffer explicit type arg",
               "namespace B; public T F<T>(T x) => x; public i32 Main() { return F::<buffer>(1); }",
               "E0503");
    expectCode("void inferred type arg",
               "namespace B; public void Noop() {} public T F<T>(T x) => x; public i32 Main() { F(Noop()); return 0; }",
               "E0503");
    expectCode("unbound function type parameter",
               "namespace B; public T Make<T>(i32 x) => 0 as T; public i32 Main() { i32 y = Make(1); return y; }",
               "E0504");
    expectCode("unbound return-only type parameter",
               "namespace B; public T Empty<T>() => 0 as T; public i32 Main() { i32 x = Empty(); return x; }",
               "E0504");
    expectCode("unbound constructor type parameter",
               "namespace B; public struct Tag<U> { public i32 X; } public i32 Main() { Tag<i32> t = Tag(1); return t.X; }",
               "E0504");
    expectCode("conflicting inferred bindings",
               "namespace B; public T F<T>(T a, T b) => a; public i32 Main() { return F(1, 2 as i64); }",
               "E0505");
    expectCode("pattern mismatch inference",
               "namespace B; public struct Box<T> { public T V; } public T U<T>(Box<T> b) => b.V; public i32 Main() { return U(5); }",
               "E0505");
    expectCode("direct layout cycle",
               "namespace B; public struct Node<T> { public T V; public Node<T> Next; } public i32 Touch(Node<i32> n) => 0; public i32 Main() => 0;",
               "E0506");
    expectCode("mutual layout cycle",
               "namespace B; public struct A<T> { public T V; public B<T> Bv; } public struct B<T> { public T V; public A<T> Av; } public i32 Touch(A<i32> a) => 0; public i32 Main() => 0;",
               "E0506");
    expectCode("growing layout cycle",
               "namespace B; public struct Box<T> { public T V; } public struct Grow<T> { public Grow<Box<T>> Next; } public i32 Touch(Grow<i32> g) => 0; public i32 Main() => 0;",
               "E0506");
    expectCode("polymorphic function recursion",
               "namespace B; public struct Box<T> { public T V; } public i32 Loop<T>(T x) => Loop::<Box<T>>(Box::<T>(x)); public i32 Main() { return Loop::<i32>(1); }",
               "E0506");
    expectCode("polymorphic method recursion",
               "namespace B; public struct Box<T> { public T V; public i32 Loop() { Box<Box<T>> b = Box::<Box<T>>(Box::<T>(V)); return b.Loop(); } } public i32 Main() { Box<i32> b = Box::<i32>(1); return b.Loop(); }",
               "E0506");
    expectCode("cached polymorphic method recursion",
               "namespace B; public struct Box<T> { public T V; public i32 Recurse() { Box<i32> fixed = Box::<i32>(0); return fixed.Recurse(); } } public i32 Main() { Box<i32> a = Box::<i32>(1); Box<i64> b = Box::<i64>(2 as i64); return a.Recurse() + b.Recurse(); }",
               "E0506");
    expectCode("orphan mutual layout cycle",
               "namespace B; public struct Tag<V> { public i32 X; } public struct A<U> { public B<U> Bv; public U V; } public struct B<U> { public A<U> Av; public U V; } public i32 Main() { Tag<A<i32>> t = Tag::<A<i32>>(1); return t.X; }",
               "E0506");
    expectCode("generic export declaration",
               "namespace B; export public T F<T>(T x) => x; public i32 Main() => 0;", "E0507");
    expectCode("generic-derived export parameter",
               "namespace B; public struct Box<T> { public T V; } export public i32 Take(Box<i32> b) => 1; public i32 Main() => 0;",
               "E0507");
    expectCode("generic-derived extern return",
               "namespace B; public struct Box<T> { public T V; } extern(\"libc.so.6\", \"ucrtbase.dll\") Box<i32> Make(); public i32 Main() => 0;",
               "E0507");
    expectCode("generic method own type parameters",
               "namespace B; public struct S { public i32 X; public T Convert<T>() => X as T; } public i32 Main() => 0;",
               "E0508");
    expectCode("instantiation type mismatch",
               "namespace B; public struct Box<T> { public T V; } public i32 Main() { Box<i32> a = Box::<i32>(1); Box<i64> b = Box::<i64>(1); a = b; return 0; }",
               "E0310");
    expectCode("generic struct direct buffer field",
               "namespace B; public struct H<T> { public buffer Data; public T V; } public i32 Main() => 0;",
               "E0319");
    expectCode("generic Main is not entry point",
               "namespace B; public T Main<T>(T x) => x;", "E0350");

    {
        const std::string spurious = R"(
namespace B;
public struct Bad<T> { public Missing M; public Bad<T> Next; public T Value; }
public struct Outer { public Bad<i32> B; }
public i32 Main() { return 0; }
)";
        Diagnostics spuriousDiags;
        analyze(spurious, spuriousDiags);
        check(hasCode(spuriousDiags, "E0205"), "failed generic clone reports unknown field E0205");
        check(!hasCode(spuriousDiags, "E0506"),
              "failed generic clone does not emit spurious layout E0506");
    }

    {
        Diagnostics typeParamDiags;
        Program manual;
        auto bad = std::make_unique<Function>();
        bad->name = "Bad";
        bad->namespaceName = "M";
        bad->isPublic = true;
        bad->returnType = Type::I32;
        Param param;
        param.name = "value";
        param.type = Type::typeParam("T");
        param.mode = Mode::Value;
        bad->params.push_back(param);
        manual.functions.push_back(std::move(bad));
        auto mainFn = std::make_unique<Function>();
        mainFn->name = "Main";
        mainFn->namespaceName = "M";
        mainFn->isPublic = true;
        mainFn->returnType = Type::I32;
        manual.functions.push_back(std::move(mainFn));
        Sema sema(manual, typeParamDiags, false);
        sema.analyze();
        check(hasCode(typeParamDiags, "E0503"),
              "escaping type parameter in concrete signature reports E0503");
    }

    Diagnostics finiteDiags;
    Program finite = analyze(R"(
namespace Fin;
public struct Phantom<U> { public i32 X; }
public struct Inner<U> { public i64 A; public i64 B; }
public struct Holder<T> { public Phantom<Inner<T>> P; }
public struct Node<T> { public Phantom<Node<T>> P; public T Value; }
public i32 Main() {
    Holder<i32> h = Holder::<i32>(Phantom::<Inner<i32>>(1));
    Inner<i32> x = Inner::<i32>(7 as i64, 8 as i64);
    Node<i32> n = Node::<i32>(Phantom::<Node<i32>>(9), 11);
    return h.P.X + ((x.A + x.B) as i32) + n.P.X + n.Value;
}
)",
                           finiteDiags);
    check(!finiteDiags.hasErrors(), "finite phantom layout should analyze cleanly");
    if (!finiteDiags.hasErrors()) {
        const StructDef* phantom = concreteStruct(finite, "Phantom", {"Inner<i32>"});
        const StructDef* inner = concreteStruct(finite, "Inner", {"i32"});
        const StructDef* holder = concreteStruct(finite, "Holder", {"i32"});
        const StructDef* node = concreteStruct(finite, "Node", {"i32"});
        check(phantom && inner && holder && node, "phantom finite instances present");
        if (inner) {
            checkEq(inner->size, 16, "orphan Inner<i32> size finalized");
            checkEq(inner->align, 8, "orphan Inner<i32> align finalized");
            checkFieldOffset(*inner, "A", 0, "Inner<i32>");
            checkFieldOffset(*inner, "B", 8, "Inner<i32>");
        }
        if (holder) {
            checkEq(holder->fields.size(), 1, "Holder<i32> field count");
            if (!holder->fields.empty()) {
                check(holder->fields[0].type.structId == (phantom ? phantom->id : -2),
                      "Holder<i32>.P points at Phantom<Inner<i32>>");
            }
        }
        check(node != nullptr, "Node<i32> finite phantom self-nesting accepted");
    }

    expectClean("ordinary recursive generic function allowed", R"(
namespace Rec;
public struct Box<T> { public T V; }
public i32 Countdown<T>(T tag, i32 n) {
    if (n <= 0) return 1;
    return Countdown(tag, n - 1) + n;
}
public i32 Main() {
    return Countdown("x", 3) + Countdown::<i64>(4 as i64, 2);
}
)");

    expectFileCode("enum vs generic function ambiguity",
                   {"namespace A; public enum Color { Red, Blue }",
                    "namespace B; public T Color<T>(T x) => x;",
                    "namespace C; using A; using B; public i32 Main() { Color c = Color.Red; return 0; }"},
                   "E0332");
    expectFileCode("enum vs generic struct ambiguity",
                   {"namespace A; public enum Color { Red, Blue }",
                    "namespace B; public struct Color<T> { public T V; }",
                    "namespace C; using A; using B; public i32 Main() { Color c = Color.Red; return 0; }"},
                   "E0332");
    expectFileClean("private foreign generic templates do not make enum lookup ambiguous",
                    {"namespace A; public enum Color { Red, Blue }",
                     "namespace B; private T Color<T>(T x) => x; private struct Other<T> { public T V; }",
                     "namespace C; using A; using B; public i32 Main() { Color c = Color.Red; return c == Color.Red ? 0 : 1; }"});
}

void testMangling() {
    Program program;
    const Type pair = [] {
        Type t = Type::structType(-1, "Pair");
        t.typeArgs = {Type::I32, Type::Str};
        t.hasExplicitTypeArgs = true;
        return t;
    }();
    const Type nested = [&] {
        Type t = Type::structType(-1, "Box");
        t.typeArgs = {pair};
        t.hasExplicitTypeArgs = true;
        return t;
    }();
    check(encodeConcreteTypeMangle(nested, program) == "T3:Box1:T4:Pair2:IS",
          "structural nested mangle matches length/count format");

    const Type boxCard = [] {
        Type t = Type::structType(0, "Box");
        t.typeArgs = {Type::I32};
        t.hasExplicitTypeArgs = true;
        return t;
    }();
    const Type boxLong = [] {
        Type t = Type::structType(1, "Box");
        t.typeArgs = {Type::I32};
        t.hasExplicitTypeArgs = true;
        return t;
    }();
    auto addStruct = [&](int id, const std::string& ns, const std::string& name) -> StructDef* {
        auto def = std::make_unique<StructDef>();
        def->id = id;
        def->namespaceName = ns;
        def->name = name;
        def->typeArgs = {Type::I32};
        StructDef* raw = def.get();
        program.structs.push_back(std::move(def));
        return raw;
    };
    (void)addStruct(0, "A", "Box");
    (void)addStruct(1, "B", "Box");
    check(encodeConcreteTypeMangle(boxCard, program) == "T5:A.Box1:I", "namespace encoded in mangle");
    check(encodeConcreteTypeMangle(boxLong, program) == "T5:B.Box1:I",
          "different namespace yields different mangle");
    check(encodeConcreteTypeMangle(boxCard, program) != encodeConcreteTypeMangle(boxLong, program),
          "namespace distinguishes otherwise identical names");

    auto addEnum = [&](int id, const std::string& ns, const std::string& name) -> EnumDef* {
        auto def = std::make_unique<EnumDef>();
        def->id = id;
        def->namespaceName = ns;
        def->name = name;
        def->typeArgs = {Type::I32};
        EnumDef* raw = def.get();
        program.enums.push_back(std::move(def));
        return raw;
    };
    (void)addEnum(0, "E", "Color");
    Type enumType = Type::enumType(0, "Color");
    enumType.typeArgs = {Type::I32};
    enumType.hasExplicitTypeArgs = true;
    check(encodeConcreteTypeMangle(enumType, program) == "E7:E.Color1:I",
          "enum template argument mangle prefix and namespace");

    const Type boxI32 = [] {
        Type t = Type::structType(-1, "Box");
        t.typeArgs = {Type::I32};
        t.hasExplicitTypeArgs = true;
        return t;
    }();
    const Type boxesI32 = [] {
        Type t = Type::structType(-1, "Boxes");
        t.typeArgs = {Type::I32};
        t.hasExplicitTypeArgs = true;
        return t;
    }();
    check(encodeConcreteTypeMangle(boxI32, program) !=
              encodeConcreteTypeMangle(boxesI32, program),
          "similar template names do not collide");
    const Type boxNestedI32 = [&] {
        Type t = Type::structType(-1, "Box");
        t.typeArgs = {boxI32};
        t.hasExplicitTypeArgs = true;
        return t;
    }();
    check(encodeConcreteTypeMangle(boxI32, program) !=
              encodeConcreteTypeMangle(boxNestedI32, program),
          "nested generic type does not collide with inner type");
    check(encodeTypeArgsMangle({boxI32, Type::I64}, program) !=
              encodeTypeArgsMangle({boxNestedI32}, program),
          "type argument list concatenation is unambiguous");
    check(encodeTypeArgsMangle({boxI32}, program) !=
              encodeTypeArgsMangle({boxI32, boxI32}, program),
          "type argument count distinguishes lists");
    check(genericArgsKey({boxI32}, program) != genericArgsKey({boxNestedI32}, program),
          "args cache key distinct for nested args");
    check(genericArgsKey({Type::I32}, program) != genericArgsKey({Type::I32, Type::I32}, program),
          "args cache key includes count prefix");

    Function fn;
    fn.name = "Id";
    fn.namespaceName = "A";
    check(genericFunctionLinkName(fn, {Type::I32}, program) == "A.Id$g1$I",
          "generic function link name");
    Function fnB;
    fnB.name = "Id";
    fnB.namespaceName = "B";
    check(genericFunctionLinkName(fnB, {Type::I32}, program) == "B.Id$g1$I",
          "generic function link namespace distinct");
    check(genericFunctionLinkName(fn, {Type::I32}, program) !=
              genericFunctionLinkName(fnB, {Type::I32}, program),
          "same template name in different namespaces distinct");
    check(genericFunctionLinkName(fn, {Type::I32, Type::I64}, program) == "A.Id$g2$IL",
          "generic function link arity and args");
    check(genericFunctionLinkName(fn, {boxI32}, program) == "A.Id$g1$T3:Box1:I",
          "generic function link nested arg");
    Function fnLong;
    fnLong.name = "Id2";
    fnLong.namespaceName = "A";
    check(genericFunctionLinkName(fn, {Type::I32}, program) !=
              genericFunctionLinkName(fnLong, {Type::I32}, program),
          "different function names distinct");

    StructDef owner;
    owner.name = "Box";
    owner.namespaceName = "A";
    check(genericMethodLinkName(owner, {Type::I32}, "Get", program) == "A.Box$g1$I$Get",
          "generic method link name");
    StructDef ownerLong;
    ownerLong.name = "Boxes";
    ownerLong.namespaceName = "A";
    check(genericMethodLinkName(owner, {Type::I32}, "Get", program) !=
              genericMethodLinkName(ownerLong, {Type::I32}, "Get", program),
          "similar owner names distinct method links");
    check(genericMethodLinkName(owner, {Type::I32}, "Get", program) !=
              genericMethodLinkName(owner, {Type::I32}, "GetAll", program),
          "method names distinct");
    check(genericMethodLinkName(owner, {Type::I32}, "Get", program) !=
              genericMethodLinkName(owner, {Type::I64}, "Get", program),
          "owner type args distinct in method links");
    check(genericMethodLinkName(owner, {boxI32}, "Get", program) ==
              "A.Box$g1$T3:Box1:I$Get",
          "nested owner args in method link");
    check(genericFunctionLinkName(fn, {Type::I32}, program) !=
              genericMethodLinkName(owner, {Type::I32}, "Get", program),
          "free function and method links distinct");

    TypeParam typeParam;
    typeParam.name = "T";
    check(genericTemplateDisplayName("Box", {typeParam}) == "Box<T>",
          "template display name");
    check(genericInstanceDisplayName("Pair", {Type::I32, Type::Str}) == "Pair<i32, str>",
          "instance display name");

    Type boxOfParam = Type::structType(-1, "Box");
    boxOfParam.typeArgs = {Type::typeParam("T")};
    boxOfParam.hasExplicitTypeArgs = true;
    check(typeContainsTypeParam(boxOfParam), "nested type parameter detected");
    check(!typeContainsTypeParam(boxI32), "concrete type has no type parameters");
    const Type substituted =
        substituteTypeParams(boxOfParam, {{"T", Type::I32}});
    check(substituted.typeArgs.size() == 1 && substituted.typeArgs[0] == Type::I32,
          "substituteTypeParams recurses into type args");
}

void testAbiClassifier() {
    const std::string source = R"(
namespace A;
public struct One<T> { public T V; }
public struct Pair<A, B> { public A First; public B Second; }
public struct Two<T> { public T A; public T B; }
public struct Triple<T> { public T A; public T B; public T C; }
public struct Nest<T> { public Pair<T, T> P; public T Tail; }
public i32 Main() {
    One<bool> ob = One(true);
    One<i32> oi = One(1);
    One<f32> of32 = One::<f32>(1.5);
    One<i64> oi64 = One(1 as i64);
    One<f64> of64 = One(2.5);
    One<str> os = One("s");
    Pair<i32, i32> pii = Pair(1, 2);
    Pair<f32, f32> pff = Pair::<f32, f32>(1.5, 2.5);
    Pair<i32, f32> pif = Pair::<i32, f32>(1, 2.5);
    Pair<i64, i64> pll = Pair::<i64, i64>(1, 2);
    Pair<f64, f64> pdd = Pair::<f64, f64>(1.5, 2.5);
    Pair<f64, i64> pdi = Pair::<f64, i64>(1.5, 2);
    Two<bool> tb = Two(true, false);
    Triple<i32> ti = Triple(1, 2, 3);
    Triple<i64> tl = Triple::<i64>(1, 2, 3);
    Nest<i32> ni = Nest::<i32>(Pair::<i32, i32>(1, 2), 3);
    Nest<f64> nd = Nest::<f64>(Pair::<f64, f64>(1.5, 2.5), 3.5);
    return 0;
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "ABI generic instance source should analyze cleanly");
    if (diags.hasErrors()) {
        for (const auto& d : diags.items()) std::cerr << "  ABI " << d.code << ": " << d.message << '\n';
        return;
    }

    const StructDef* oneBool = concreteStruct(program, "One", {"bool"});
    const StructDef* oneI32 = concreteStruct(program, "One", {"i32"});
    const StructDef* oneF32 = concreteStruct(program, "One", {"f32"});
    const StructDef* oneI64 = concreteStruct(program, "One", {"i64"});
    const StructDef* oneF64 = concreteStruct(program, "One", {"f64"});
    const StructDef* oneStr = concreteStruct(program, "One", {"str"});
    const StructDef* pairII = concreteStruct(program, "Pair", {"i32", "i32"});
    const StructDef* pairFF = concreteStruct(program, "Pair", {"f32", "f32"});
    const StructDef* pairIF = concreteStruct(program, "Pair", {"i32", "f32"});
    const StructDef* pairLL = concreteStruct(program, "Pair", {"i64", "i64"});
    const StructDef* pairDD = concreteStruct(program, "Pair", {"f64", "f64"});
    const StructDef* pairDI = concreteStruct(program, "Pair", {"f64", "i64"});
    const StructDef* twoBool = concreteStruct(program, "Two", {"bool"});
    const StructDef* tripleI = concreteStruct(program, "Triple", {"i32"});
    const StructDef* tripleL = concreteStruct(program, "Triple", {"i64"});
    const StructDef* nestI = concreteStruct(program, "Nest", {"i32"});
    const StructDef* nestF = concreteStruct(program, "Nest", {"f64"});

    expectSysV(program, oneBool, 1, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, oneI32, 4, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, oneF32, 4, false, {abi::SysVClass::Sse}, 0, 1);
    expectSysV(program, oneI64, 8, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, oneF64, 8, false, {abi::SysVClass::Sse}, 0, 1);
    expectSysV(program, oneStr, 8, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, pairII, 8, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, pairFF, 8, false, {abi::SysVClass::Sse}, 0, 1);
    expectSysV(program, pairIF, 8, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, pairLL, 16, false,
               {abi::SysVClass::Integer, abi::SysVClass::Integer}, 2, 0);
    expectSysV(program, pairDD, 16, false,
               {abi::SysVClass::Sse, abi::SysVClass::Sse}, 0, 2);
    expectSysV(program, pairDI, 16, false,
               {abi::SysVClass::Sse, abi::SysVClass::Integer}, 1, 1);
    expectSysV(program, twoBool, 2, false, {abi::SysVClass::Integer}, 1, 0);
    expectSysV(program, tripleI, 12, false,
               {abi::SysVClass::Integer, abi::SysVClass::Integer}, 2, 0);
    expectSysV(program, tripleL, 24, true, {}, 0, 0);
    expectSysV(program, nestI, 12, false,
               {abi::SysVClass::Integer, abi::SysVClass::Integer}, 2, 0);
    expectSysV(program, nestF, 24, true, {}, 0, 0);

    expectWindows(program, oneBool, 1);
    expectWindows(program, twoBool, 2);
    expectWindows(program, oneI32, 4);
    expectWindows(program, oneF32, 4);
    expectWindows(program, oneI64, 8);
    expectWindows(program, oneF64, 8);
    expectWindows(program, oneStr, 8);
    expectWindows(program, pairII, 8);
    expectWindows(program, pairFF, 8);
    expectWindows(program, pairIF, 8);
    expectWindows(program, pairLL, 16);
    expectWindows(program, pairDD, 16);
    expectWindows(program, pairDI, 16);
    expectWindows(program, tripleI, 12);
    expectWindows(program, tripleL, 24);
    expectWindows(program, nestI, 12);
    expectWindows(program, nestF, 24);
}

void testCodegenSymbols() {
    const std::string source = R"(
namespace G;
using std;

public struct Box<T> {
    public T Value;
    public T Get() => Value;
    public mut void Set(T v) { Value = v; }
}
public struct Unused<T> {
    public T V;
    public T Get() => V;
}
public T Id<T>(T x) {
    T y = x;
    return y;
}
public T UnusedFn<T>(T x) => x + 1;
private i64 DeadId(i64 x) => Id::<i64>(x);
private i64 DeadGet(i64 x) {
    Box<i64> b = Box::<i64>(x);
    return b.Get();
}
public i32 Main() {
    Box<i32> b = Box::<i32>(Id(7));
    return b.Get();
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "codegen symbol source should analyze cleanly");
    if (diags.hasErrors()) return;

    const Function* deadId = functionByLinkName(program, "G.Id$g1$L");
    const Function* deadGet = functionByLinkName(program, "G.Box$g1$L$Get");
    const Function* reachableId = functionByLinkName(program, "G.Id$g1$I");
    const Function* reachableGet = functionByLinkName(program, "G.Box$g1$I$Get");
    check(deadId != nullptr, "unreachable Id<i64> clone exists before codegen");
    check(deadGet != nullptr, "unreachable Box<i64>.Get clone exists before codegen");
    check(reachableId != nullptr, "reachable Id<i32> clone exists");
    check(reachableGet != nullptr, "reachable Box<i32>.Get clone exists");
    check(functionByLinkName(program, "G.UnusedFn$g1$I") == nullptr,
          "unused generic template is never cloned");
    check(concreteStruct(program, "Unused", {"i32"}) == nullptr,
          "unused generic struct template is never cloned");

    Diagnostics codegenDiags;
    Codegen codegen(program, codegenDiags, Target::LinuxX64, false);
    const MachineModule module = codegen.generate();
    check(!codegenDiags.hasErrors(), "generic codegen symbol source generates cleanly");
    std::set<std::string> symbols;
    for (const auto& symbol : module.symbols) symbols.insert(symbol.name);
    check(symbols.count("G.Main") == 1, "Main symbol emitted");
    check(symbols.count("G.Id$g1$I") == 1, "reachable generic function symbol emitted");
    check(symbols.count("G.Box$g1$I$Get") == 1, "reachable generic method symbol emitted");
    check(symbols.count("G.Id$g1$L") == 0, "unreachable generic function instance absent");
    check(symbols.count("G.Box$g1$L$Get") == 0, "unreachable generic method instance absent");
    for (const auto& name : symbols) {
        check(name.find("Unused") == std::string::npos,
              "unused generic template has no emitted symbol: " + name);
    }

    Diagnostics mainDiags;
    Program mainProgram = analyzeFiles(
        {"namespace Lib; public T Main<T>(T x) { T y = x; return y; }",
         "namespace App; using Lib; public i32 Main() { return Lib.Main::<i32>(7); }"},
        mainDiags);
    check(!mainDiags.hasErrors(), "generic Main multi-file source should analyze cleanly");
    if (!mainDiags.hasErrors()) {
        const Function* genericMain = functionByLinkName(mainProgram, "Lib.Main$g1$I");
        const Function* concreteMain = functionByLinkName(mainProgram, "App.Main");
        check(genericMain != nullptr && genericMain->templateOrigin >= 0,
              "generic Main clone exists as template clone");
        check(concreteMain != nullptr && concreteMain->templateOrigin < 0,
              "concrete non-generic Main exists");
        Diagnostics mainCodegenDiags;
        Codegen mainCodegen(mainProgram, mainCodegenDiags, Target::LinuxX64, false);
        const MachineModule mainModule = mainCodegen.generate();
        check(!mainCodegenDiags.hasErrors(), "generic Main cross-file codegen clean");
        std::set<std::string> mainSymbols;
        for (const auto& symbol : mainModule.symbols) mainSymbols.insert(symbol.name);
        check(mainSymbols.count("App.Main") == 1, "concrete Main is emitted");
        check(mainSymbols.count("Lib.Main$g1$I") == 1, "generic Main clone is emitted as callee");
        std::uint32_t mainOffset = 0;
        std::uint32_t cloneOffset = 0;
        bool haveMainOffset = false;
        bool haveCloneOffset = false;
        for (const auto& symbol : mainModule.symbols) {
            if (symbol.name == "App.Main") {
                mainOffset = symbol.offset;
                haveMainOffset = true;
            } else if (symbol.name == "Lib.Main$g1$I") {
                cloneOffset = symbol.offset;
                haveCloneOffset = true;
            }
        }
        bool stubCallsMain = false;
        bool stubCallsClone = false;
        const std::size_t stubLimit = std::min<std::size_t>(mainModule.text.size(), 64);
        for (std::size_t i = 0; i + 5 <= stubLimit; ++i) {
            if (mainModule.text[i] != 0xE8) continue;
            std::int32_t rel = 0;
            for (int b = 0; b < 4; ++b) {
                rel |= static_cast<std::int32_t>(mainModule.text[i + 1 + static_cast<std::size_t>(b)])
                       << (8 * b);
            }
            const auto target = static_cast<std::int64_t>(i) + 5 + rel;
            if (haveMainOffset && target == static_cast<std::int64_t>(mainOffset)) stubCallsMain = true;
            if (haveCloneOffset && target == static_cast<std::int64_t>(cloneOffset)) stubCallsClone = true;
        }
        check(stubCallsMain && !stubCallsClone,
              "entry stub calls concrete Main, not generic Main clone");
    }
}

} // namespace

int main() {
    testLexerAndParser();
    testSubstitutionLayoutAndMethods();
    testInferenceAndDiagnostics();
    testMangling();
    testAbiClassifier();
    testCodegenSymbols();
    if (failures != 0) {
        std::cerr << failures << " generics unit check(s) failed\n";
    }
    return failures == 0 ? 0 : 1;
}
