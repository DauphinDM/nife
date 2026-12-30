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
#include <unordered_map>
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
        for (auto& decl : part.constants) program.constants.push_back(std::move(decl));
        for (auto& def : part.delegates) program.delegates.push_back(std::move(def));
        for (auto& def : part.structTemplates) program.structTemplates.push_back(std::move(def));
        for (auto& def : part.enumTemplates) program.enumTemplates.push_back(std::move(def));
        for (auto& fn : part.functionTemplates) program.functionTemplates.push_back(std::move(fn));
        for (auto& def : part.delegateTemplates) program.delegateTemplates.push_back(std::move(def));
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

int countConcreteEnumInstances(const Program& program, std::string_view name,
                               std::initializer_list<std::string_view> args) {
    int count = 0;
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
        if (match) ++count;
    }
    return count;
}

int countGenericEnumClones(const Program& program) {
    int count = 0;
    for (const auto& up : program.enums) {
        if (up && up->templateOrigin >= 0) ++count;
    }
    return count;
}

const EnumVariant* enumVariantNamed(const EnumDef& def, std::string_view name) {
    for (const auto& variant : def.variants) {
        if (variant.name == name) return &variant;
    }
    return nullptr;
}

Type concreteEnumType(const EnumDef& def) {
    Type type = def.hasPayload ? Type::payloadEnumType(def.id, def.name)
                               : Type::enumType(def.id, def.name);
    type.typeArgs = def.typeArgs;
    type.hasExplicitTypeArgs = true;
    return type;
}

const EnumDef* plainEnum(const Program& program, std::string_view name) {
    for (const auto& up : program.enums) {
        if (up && up->name == name && up->templateOrigin < 0) return up.get();
    }
    return nullptr;
}

const StructDef* plainStruct(const Program& program, std::string_view name) {
    for (const auto& up : program.structs) {
        if (up && up->name == name && up->templateOrigin < 0) return up.get();
    }
    return nullptr;
}

const Function* plainFunction(const Program& program, std::string_view name) {
    for (const auto& up : program.functions) {
        if (up && up->name == name && !up->isMethod && up->templateOrigin < 0) return up.get();
    }
    return nullptr;
}

void checkPattern(const Pattern& pattern, int enumId, int variant, std::int32_t discriminant,
                  std::string_view path, bool hasBindingList, std::size_t bindingCount,
                  const std::string& label) {
    check(!pattern.malformed, label + " not malformed");
    checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(pattern.enumId)),
            static_cast<std::uint64_t>(static_cast<std::uint32_t>(enumId)), label + " enumId");
    checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(pattern.variant)),
            static_cast<std::uint64_t>(static_cast<std::uint32_t>(variant)), label + " variant");
    checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(pattern.discriminant)),
            static_cast<std::uint64_t>(static_cast<std::uint32_t>(discriminant)),
            label + " discriminant");
    check(pattern.path == path, label + " path '" + pattern.path + "'");
    check(pattern.hasBindingList == hasBindingList, label + " hasBindingList");
    checkEq(pattern.bindings.size(), bindingCount, label + " binding count");
}

void checkPayloadEnumWindows(const abi::WindowsClassification& actual, const std::string& label,
                             std::uint32_t size) {
    checkEq(actual.size, size, label + " size");
    check(!actual.direct, label + " direct false");
    check(actual.byReference, label + " byReference");
    check(actual.sret, label + " sret");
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
    expectClean("generic method own type parameters",
                "namespace B; public struct S { public i32 X; public T Convert<T>() => X as T; } "
                "public i32 Main() { S s = S(1); return s.Convert::<i32>(); }");
    expectCode("instantiation type mismatch",
               "namespace B; public struct Box<T> { public T V; } public i32 Main() { Box<i32> a = Box::<i32>(1); Box<i64> b = Box::<i64>(1); a = b; return 0; }",
               "E0310");
    expectClean("generic struct direct buffer field",
                "namespace B; public struct H<T> { public buffer Data; public T V; } public i32 Main() => 0;");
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

void testGenericEnumSubstitutionAndLayout() {
    const std::string source = R"(
namespace G2;
using std;

public enum Color { Red, Green = 5, Blue }
public struct Box<T> { public T V; public T Get() => V; }
public struct Pair<A, B> { public A First; public B Second; }
public enum Option<T> { None, Some(T) }
public enum Result<T, E> { Ok(T), Err(E) }
public enum Tagged<T> {
    First(T) = 10,
    Second,
    Third(T, i32) = -3,
    Last,
}
public enum Unit<T> { A = 7, B, C = -2 }
public enum Holder<T> { H(Box<T>), P(Pair<T, str>) }
public enum PairResult<A, B> { Both(A, B), Only(A), Empty }
public enum Unused<T> { X(T), Y }
public struct Container<T> {
    public Option<T> Item;
    public Result<T, str> Last;
}
public struct Wrap {
    public Option<i32> O;
    public i32 N;
}
private i32 UnwrapOpt(Option<i32> o) {
    match (o) {
        Option.None => { return 0; }
        Option.Some(v) => { return v; }
    }
    return -1;
}
private i32 UnwrapStr(Option<str> o) {
    return match (o) {
        Option.None => -1,
        Option.Some(s) => Str.Length(s),
    };
}
private i32 UnwrapNested(Option<Option<i32>> o) {
    return match (o) {
        Option.None => -1,
        Option.Some(inner) => match (inner) {
            Option.None => -2,
            Option.Some(x) => x,
        },
    };
}
private i32 ScoreResult(Result<i32, str> r) {
    match (r) {
        Result.Ok(v) => { return v; }
        Result.Err(s) => { return 0 - Str.Length(s); }
    }
    return -100;
}
private i32 ScoreTagged(Tagged<i32> t) {
    match (t) {
        Tagged.First(v) => { return v; }
        Tagged.Second => { return 20; }
        Tagged.Third(v, n) => { return v + n; }
        Tagged.Last => { return 40; }
    }
    return -1;
}
private i32 ScoreUnit(Unit<i64> u) {
    match (u) {
        Unit.A => { return 1; }
        Unit.B => { return 2; }
        Unit.C => { return 3; }
    }
    return 0;
}
private i32 ScorePairResult(PairResult<i32, str> pr) {
    return match (pr) {
        PairResult.Both(n, s) => n + Str.Length(s),
        PairResult.Only(n) => n,
        PairResult.Empty => 0,
    };
}
private i32 ScoreHolder(Holder<i32> h) {
    return match (h) {
        Holder.H(b) => b.Get(),
        Holder.P(p) => p.First + Str.Length(p.Second),
    };
}
public i32 Main() {
    Option<i32> oi = Option::<i32>.Some(1);
    Option<i32> oi2 = Option.Some(2);
    Option<i32> on = Option::<i32>.None;
    Option<i64> ol = Option::<i64>.Some(3 as i64);
    Option<str> os = Option.Some("abc");
    Option<Color> oc = Option.Some(Color.Green);
    Option<Option<i32>> oo = Option.Some(Option::<i32>.Some(4));
    Option<Box<i32>> ob = Option.Some(Box::<i32>(5));
    Result<i32, str> r = Result::<i32, str>.Ok(6);
    Result<i32, str> re = Result::<i32, str>.Err("xy");
    Result<i32, i32> rii = Result::<i32, i32>.Ok(7);
    Tagged<i32> tf = Tagged::<i32>.First(8);
    Tagged<i32> tt = Tagged::<i32>.Third(9, 1);
    Tagged<i32> ts = Tagged::<i32>.Second;
    Tagged<i32> tl = Tagged::<i32>.Last;
    Unit<i64> ua = Unit::<i64>.A;
    Holder<i32> hh = Holder::<i32>.H(Box::<i32>(10));
    Holder<i32> hp = Holder.P(Pair::<i32, str>(11, "z"));
    PairResult<i32, str> pr = PairResult.Both(12, "qw");
    Container<i32> c = Container::<i32>(oi, r);
    Wrap w = Wrap(oi, 1);
    if (UnwrapOpt(oi) != 1 || UnwrapOpt(oi2) != 2 || UnwrapOpt(on) != 0) { return 1; }
    if (UnwrapStr(os) != 3) { return 2; }
    if (UnwrapNested(oo) != 4) { return 3; }
    if (ScoreResult(r) != 6 || ScoreResult(re) != -2) { return 4; }
    if (ScoreTagged(tf) != 8 || ScoreTagged(tt) != 10 ||
        ScoreTagged(ts) != 20 || ScoreTagged(tl) != 40) { return 5; }
    if (ScoreUnit(ua) != 1) { return 6; }
    if (ScorePairResult(pr) != 14) { return 7; }
    if (ScoreHolder(hh) != 10 || ScoreHolder(hp) != 12) { return 8; }
    if (UnwrapOpt(c.Item) != 1 || UnwrapOpt(w.O) != 1 || w.N != 1) { return 9; }
    return 0;
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "generic enum substitution/layout source should analyze cleanly");
    if (diags.hasErrors()) {
        for (const auto& d : diags.items()) std::cerr << "  " << d.code << ": " << d.message << '\n';
        return;
    }

    checkEq(program.enumTemplates.size(), 7, "seven generic enum templates retained separately");
    checkEq(countGenericEnumClones(program), 12, "one generic enum clone per concrete instance");
    const int optionTemplate = templateEnumIndex(program, "Option");
    check(optionTemplate >= 0, "Option template index present");

    const EnumDef* color = plainEnum(program, "Color");
    const EnumDef* optI32 = concreteEnum(program, "Option", {"i32"});
    const EnumDef* optI64 = concreteEnum(program, "Option", {"i64"});
    const EnumDef* optStr = concreteEnum(program, "Option", {"str"});
    const EnumDef* optColor = concreteEnum(program, "Option", {"Color"});
    const EnumDef* optOpt = concreteEnum(program, "Option", {"Option<i32>"});
    const EnumDef* optBox = concreteEnum(program, "Option", {"Box<i32>"});
    const EnumDef* resIS = concreteEnum(program, "Result", {"i32", "str"});
    const EnumDef* resII = concreteEnum(program, "Result", {"i32", "i32"});
    const EnumDef* taggedI = concreteEnum(program, "Tagged", {"i32"});
    const EnumDef* unitL = concreteEnum(program, "Unit", {"i64"});
    const EnumDef* holderI = concreteEnum(program, "Holder", {"i32"});
    const EnumDef* pairRes = concreteEnum(program, "PairResult", {"i32", "str"});
    check(color && optI32 && optI64 && optStr && optColor && optOpt && optBox && resIS &&
              resII && taggedI && unitL && holderI && pairRes,
          "all expected generic enum instances present");
    if (!(color && optI32 && optI64 && optStr && optColor && optOpt && optBox && resIS &&
          resII && taggedI && unitL && holderI && pairRes)) {
        return;
    }

    const EnumDef* optionTmpl = templateEnum(program, "Option");
    check(optionTmpl != nullptr, "Option template present");
    if (optionTmpl) {
        check(optionTmpl->typeParams.size() == 1 && optionTmpl->typeParams[0].name == "T",
              "Option template type parameter T");
        const EnumVariant* tmplNone = enumVariantNamed(*optionTmpl, "None");
        const EnumVariant* tmplSome = enumVariantNamed(*optionTmpl, "Some");
        check(tmplNone && tmplSome, "Option template variants present");
        if (tmplNone) {
            check(!tmplNone->hasPayloadList && tmplNone->payloadTypes.empty(),
                  "Option template None payloadless");
        }
        if (tmplSome) {
            check(tmplSome->hasPayloadList && tmplSome->payloadTypes.size() == 1 &&
                      tmplSome->payloadTypes[0] == Type::typeParam("T"),
                  "Option template Some payload retains type parameter T");
        }
    }
    check(templateEnum(program, "Result") != nullptr, "Result template present");
    check(templateEnum(program, "Unused") != nullptr, "Unused template retained without clones");
    check(concreteEnum(program, "Unused", {"i32"}) == nullptr,
          "unused generic enum template is never cloned");
    check(concreteEnum(program, "Option", {"f64"}) == nullptr, "unused Option<f64> absent");

    checkEq(countConcreteEnumInstances(program, "Option", {"i32"}), 1,
            "Option<i32> cached once");
    checkEq(countConcreteEnumInstances(program, "Option", {"i64"}), 1,
            "Option<i64> cached once");
    checkEq(countConcreteEnumInstances(program, "Option", {"Option<i32>"}), 1,
            "Option<Option<i32>> cached once");
    checkEq(countConcreteEnumInstances(program, "Result", {"i32", "str"}), 1,
            "Result<i32, str> cached once");
    checkEq(countConcreteEnumInstances(program, "Holder", {"i32"}), 1,
            "Holder<i32> cached once");

    checkEq(static_cast<std::uint64_t>(optI32->templateOrigin),
            static_cast<std::uint64_t>(optionTemplate), "Option<i32> template origin");
    check(optI32->typeParams.empty(), "Option<i32> clone type parameters cleared");
    check(optI32->typeArgs.size() == 1 && optI32->typeArgs[0] == Type::I32,
          "Option<i32> concrete type args");
    check(optI32->id != optI64->id && optI32->id != optOpt->id && optI64->id != optOpt->id,
          "Option instances have distinct enum ids");
    check(concreteEnumType(*optI32) != concreteEnumType(*optI64),
          "Option<i32> and Option<i64> are distinct types");
    check(typeName(concreteEnumType(*optI32)) == "Option<i32>" &&
              typeName(concreteEnumType(*optI64)) == "Option<i64>" &&
              typeName(concreteEnumType(*optOpt)) == "Option<Option<i32>>",
          "generic enum instance display names");
    check(concreteEnumType(*optI32).isPayloadEnum() && concreteEnumType(*optI32).isAggregate() &&
              concreteEnumType(*optI32).isEnum(),
          "generic payload enum type classification");
    check(concreteEnumType(*unitL).kind == Type::Kind::Enum && !unitL->hasPayload,
          "payload-free generic enum stays scalar enum kind");

    check(optI32->hasPayload && optI32->variants.size() == 2, "Option<i32> payload metadata");
    const EnumVariant* some32 = enumVariantNamed(*optI32, "Some");
    const EnumVariant* none32 = enumVariantNamed(*optI32, "None");
    check(some32 && none32, "Option<i32> variants present");
    if (some32 && none32) {
        check(some32->hasPayloadList && some32->payloadTypes.size() == 1 &&
                  some32->payloadTypes[0] == Type::I32,
              "Option<i32>.Some payload substituted i32");
        check(some32->payloadOffsets.size() == 1 && some32->payloadOffsets[0] == 0,
              "Option<i32>.Some payload offset 0");
        checkEq(static_cast<std::uint32_t>(some32->value), 1,
                "Option<i32>.Some discriminant");
        check(!some32->hasExplicitValue, "Option<i32>.Some implicit discriminant");
        check(!none32->hasPayloadList && none32->payloadTypes.empty() &&
                  none32->payloadOffsets.empty(),
              "Option<i32>.None has no payload");
        checkEq(static_cast<std::uint32_t>(none32->value), 0,
                "Option<i32>.None discriminant");
    }

    const EnumVariant* some64 = enumVariantNamed(*optI64, "Some");
    check(some64 && some64->payloadTypes.size() == 1 && some64->payloadTypes[0] == Type::I64,
          "Option<i64>.Some payload substituted i64");
    const EnumVariant* someStr = enumVariantNamed(*optStr, "Some");
    check(someStr && someStr->payloadTypes.size() == 1 && someStr->payloadTypes[0] == Type::Str,
          "Option<str>.Some payload substituted str");
    const EnumVariant* someColor = enumVariantNamed(*optColor, "Some");
    check(someColor && someColor->payloadTypes.size() == 1 &&
              someColor->payloadTypes[0] == Type::enumType(color->id, "Color"),
          "Option<Color>.Some payload substituted scalar enum");
    const EnumVariant* someOpt = enumVariantNamed(*optOpt, "Some");
    check(someOpt && someOpt->payloadTypes.size() == 1 &&
              someOpt->payloadTypes[0] == concreteEnumType(*optI32),
          "Option<Option<i32>>.Some payload points at cached inner clone");
    const EnumVariant* someBox = enumVariantNamed(*optBox, "Some");
    const StructDef* box32 = concreteStruct(program, "Box", {"i32"});
    const StructDef* pairIS = concreteStruct(program, "Pair", {"i32", "str"});
    check(box32 && pairIS, "generic structs used as enum payloads present");
    if (someBox && box32) {
        check(someBox->payloadTypes.size() == 1 &&
                  someBox->payloadTypes[0].kind == Type::Kind::Struct &&
                  someBox->payloadTypes[0].structId == box32->id &&
                  typeName(someBox->payloadTypes[0]) == "Box<i32>",
              "Option<Box<i32>>.Some payload substituted generic struct");
    }

    checkEq(optI32->size, 8, "Option<i32> size");
    checkEq(optI32->align, 4, "Option<i32> align");
    checkEq(optI32->payloadOffset, 4, "Option<i32> payloadOffset");
    checkEq(optI32->payloadAlign, 4, "Option<i32> payloadAlign");
    checkEq(optI32->payloadSize, 4, "Option<i32> payloadSize");
    checkEq(optI64->size, 16, "Option<i64> size");
    checkEq(optI64->align, 8, "Option<i64> align");
    checkEq(optI64->payloadOffset, 8, "Option<i64> payloadOffset");
    checkEq(optI64->payloadAlign, 8, "Option<i64> payloadAlign");
    checkEq(optI64->payloadSize, 8, "Option<i64> payloadSize");
    checkEq(optStr->size, 16, "Option<str> size");
    checkEq(optStr->align, 8, "Option<str> align");
    checkEq(optStr->payloadOffset, 8, "Option<str> payloadOffset");
    checkEq(optStr->payloadAlign, 8, "Option<str> payloadAlign");
    checkEq(optStr->payloadSize, 8, "Option<str> payloadSize");
    checkEq(optColor->size, 8, "Option<Color> size");
    checkEq(optColor->align, 4, "Option<Color> align");
    checkEq(optColor->payloadOffset, 4, "Option<Color> payloadOffset");
    checkEq(optColor->payloadAlign, 4, "Option<Color> payloadAlign");
    checkEq(optColor->payloadSize, 4, "Option<Color> payloadSize");
    checkEq(optOpt->size, 12, "Option<Option<i32>> size");
    checkEq(optOpt->align, 4, "Option<Option<i32>> align");
    checkEq(optOpt->payloadOffset, 4, "Option<Option<i32>> payloadOffset");
    checkEq(optOpt->payloadAlign, 4, "Option<Option<i32>> payloadAlign");
    checkEq(optOpt->payloadSize, 8, "Option<Option<i32>> payloadSize");
    checkEq(optBox->size, 8, "Option<Box<i32>> size");
    checkEq(optBox->align, 4, "Option<Box<i32>> align");
    checkEq(optBox->payloadOffset, 4, "Option<Box<i32>> payloadOffset");
    checkEq(optBox->payloadAlign, 4, "Option<Box<i32>> payloadAlign");
    checkEq(optBox->payloadSize, 4, "Option<Box<i32>> payloadSize");

    check(resIS->hasPayload && resIS->variants.size() == 2, "Result<i32, str> metadata");
    checkEq(resIS->size, 16, "Result<i32, str> size");
    checkEq(resIS->align, 8, "Result<i32, str> align");
    checkEq(resIS->payloadOffset, 8, "Result<i32, str> payloadOffset");
    checkEq(resIS->payloadAlign, 8, "Result<i32, str> payloadAlign");
    checkEq(resIS->payloadSize, 8, "Result<i32, str> payloadSize");
    const EnumVariant* okIS = enumVariantNamed(*resIS, "Ok");
    const EnumVariant* errIS = enumVariantNamed(*resIS, "Err");
    check(okIS && errIS, "Result<i32, str> variants present");
    if (okIS && errIS) {
        check(okIS->payloadTypes.size() == 1 && okIS->payloadTypes[0] == Type::I32,
              "Result<i32, str>.Ok T substituted i32");
        check(okIS->payloadOffsets.size() == 1 && okIS->payloadOffsets[0] == 0,
              "Result<i32, str>.Ok payload offset");
        check(errIS->payloadTypes.size() == 1 && errIS->payloadTypes[0] == Type::Str,
              "Result<i32, str>.Err E substituted str");
        check(errIS->payloadOffsets.size() == 1 && errIS->payloadOffsets[0] == 0,
              "Result<i32, str>.Err payload offset");
        checkEq(static_cast<std::uint32_t>(okIS->value), 0, "Result<i32, str>.Ok discriminant");
        checkEq(static_cast<std::uint32_t>(errIS->value), 1, "Result<i32, str>.Err discriminant");
    }
    checkEq(resII->size, 8, "Result<i32, i32> size");
    checkEq(resII->align, 4, "Result<i32, i32> align");
    checkEq(resII->payloadOffset, 4, "Result<i32, i32> payloadOffset");
    checkEq(resII->payloadAlign, 4, "Result<i32, i32> payloadAlign");
    checkEq(resII->payloadSize, 4, "Result<i32, i32> payloadSize");
    const EnumVariant* okII = enumVariantNamed(*resII, "Ok");
    const EnumVariant* errII = enumVariantNamed(*resII, "Err");
    check(okII && errII, "Result<i32, i32> variants present");
    if (okII && errII) {
        check(okII->payloadTypes.size() == 1 && okII->payloadTypes[0] == Type::I32,
              "Result<i32, i32>.Ok T substituted i32");
        check(okII->payloadOffsets.size() == 1 && okII->payloadOffsets[0] == 0,
              "Result<i32, i32>.Ok payload offset");
        check(errII->payloadTypes.size() == 1 && errII->payloadTypes[0] == Type::I32,
              "Result<i32, i32>.Err E substituted i32");
    }

    checkEq(taggedI->size, 12, "Tagged<i32> size");
    checkEq(taggedI->align, 4, "Tagged<i32> align");
    checkEq(taggedI->payloadOffset, 4, "Tagged<i32> payloadOffset");
    checkEq(taggedI->payloadAlign, 4, "Tagged<i32> payloadAlign");
    checkEq(taggedI->payloadSize, 8, "Tagged<i32> payloadSize");
    const EnumVariant* tFirst = enumVariantNamed(*taggedI, "First");
    const EnumVariant* tSecond = enumVariantNamed(*taggedI, "Second");
    const EnumVariant* tThird = enumVariantNamed(*taggedI, "Third");
    const EnumVariant* tLast = enumVariantNamed(*taggedI, "Last");
    check(tFirst && tSecond && tThird && tLast, "Tagged<i32> variants present");
    if (tFirst && tSecond && tThird && tLast) {
        checkEq(static_cast<std::uint32_t>(tFirst->value), 10, "Tagged.First discriminant");
        check(tFirst->hasExplicitValue && tFirst->payloadTypes.size() == 1 &&
                  tFirst->payloadTypes[0] == Type::I32,
              "Tagged.First explicit i32 payload");
        checkEq(static_cast<std::uint32_t>(tSecond->value), 11, "Tagged.Second auto discriminant");
        check(!tSecond->hasExplicitValue && tSecond->payloadTypes.empty(),
              "Tagged.Second unit variant");
        checkEq(static_cast<std::uint32_t>(tThird->value),
                static_cast<std::uint32_t>(-3), "Tagged.Third discriminant");
        check(tThird->hasExplicitValue && tThird->payloadTypes.size() == 2 &&
                  tThird->payloadTypes[0] == Type::I32 &&
                  tThird->payloadTypes[1] == Type::I32,
              "Tagged.Third explicit payload substitution");
        check(tThird->payloadOffsets.size() == 2 && tThird->payloadOffsets[0] == 0 &&
                  tThird->payloadOffsets[1] == 4,
              "Tagged.Third payload offsets");
        checkEq(static_cast<std::uint32_t>(tLast->value),
                static_cast<std::uint32_t>(-2), "Tagged.Last auto discriminant");
        check(!tLast->hasExplicitValue && tLast->payloadTypes.empty(),
              "Tagged.Last unit variant");
    }

    check(!unitL->hasPayload, "Unit<i64> has no payload");
    checkEq(unitL->size, 4, "Unit<i64> size");
    checkEq(unitL->align, 4, "Unit<i64> align");
    checkEq(unitL->payloadSize, 0, "Unit<i64> payloadSize");
    const EnumVariant* uA = enumVariantNamed(*unitL, "A");
    const EnumVariant* uB = enumVariantNamed(*unitL, "B");
    const EnumVariant* uC = enumVariantNamed(*unitL, "C");
    check(uA && uB && uC, "Unit<i64> variants present");
    if (uA && uB && uC) {
        checkEq(static_cast<std::uint32_t>(uA->value), 7, "Unit.A discriminant");
        checkEq(static_cast<std::uint32_t>(uB->value), 8, "Unit.B auto discriminant");
        checkEq(static_cast<std::uint32_t>(uC->value),
                static_cast<std::uint32_t>(-2), "Unit.C discriminant");
        check(uA->hasExplicitValue && !uB->hasExplicitValue && uC->hasExplicitValue,
              "Unit explicit discriminant metadata");
        check(uA->payloadTypes.empty() && uB->payloadTypes.empty() && uC->payloadTypes.empty(),
              "Unit variants payloadless");
    }

    checkEq(holderI->size, 24, "Holder<i32> size");
    checkEq(holderI->align, 8, "Holder<i32> align");
    checkEq(holderI->payloadOffset, 8, "Holder<i32> payloadOffset");
    checkEq(holderI->payloadAlign, 8, "Holder<i32> payloadAlign");
    checkEq(holderI->payloadSize, 16, "Holder<i32> payloadSize");
    const EnumVariant* hH = enumVariantNamed(*holderI, "H");
    const EnumVariant* hP = enumVariantNamed(*holderI, "P");
    check(hH && hP, "Holder<i32> variants present");
    if (hH && hP && box32 && pairIS) {
        check(hH->payloadTypes.size() == 1 && hH->payloadTypes[0].kind == Type::Kind::Struct &&
                  hH->payloadTypes[0].structId == box32->id,
              "Holder<i32>.H payload Box<i32>");
        check(hH->payloadOffsets.size() == 1 && hH->payloadOffsets[0] == 0,
              "Holder<i32>.H payload offset");
        check(hP->payloadTypes.size() == 1 && hP->payloadTypes[0].kind == Type::Kind::Struct &&
                  hP->payloadTypes[0].structId == pairIS->id,
              "Holder<i32>.P payload Pair<i32, str>");
        check(hP->payloadOffsets.size() == 1 && hP->payloadOffsets[0] == 0,
              "Holder<i32>.P payload offset");
    }

    checkEq(pairRes->size, 24, "PairResult<i32, str> size");
    checkEq(pairRes->align, 8, "PairResult<i32, str> align");
    checkEq(pairRes->payloadOffset, 8, "PairResult<i32, str> payloadOffset");
    checkEq(pairRes->payloadAlign, 8, "PairResult<i32, str> payloadAlign");
    checkEq(pairRes->payloadSize, 16, "PairResult<i32, str> payloadSize");
    const EnumVariant* prBoth = enumVariantNamed(*pairRes, "Both");
    const EnumVariant* prOnly = enumVariantNamed(*pairRes, "Only");
    const EnumVariant* prEmpty = enumVariantNamed(*pairRes, "Empty");
    check(prBoth && prOnly && prEmpty, "PairResult<i32, str> variants present");
    if (prBoth && prOnly && prEmpty) {
        check(prBoth->payloadTypes.size() == 2 && prBoth->payloadTypes[0] == Type::I32 &&
                  prBoth->payloadTypes[1] == Type::Str,
              "PairResult.Both payload substitution");
        check(prBoth->payloadOffsets.size() == 2 && prBoth->payloadOffsets[0] == 0 &&
                  prBoth->payloadOffsets[1] == 8,
              "PairResult.Both payload offsets");
        check(prOnly->payloadTypes.size() == 1 && prOnly->payloadTypes[0] == Type::I32,
              "PairResult.Only payload substitution");
        check(prOnly->payloadOffsets.size() == 1 && prOnly->payloadOffsets[0] == 0,
              "PairResult.Only payload offset");
        check(prEmpty->payloadTypes.empty() && prEmpty->payloadOffsets.empty(),
              "PairResult.Empty payloadless");
    }

    const StructDef* containerI = concreteStruct(program, "Container", {"i32"});
    check(containerI != nullptr, "Container<i32> struct clone present");
    if (containerI) {
        checkEq(containerI->size, 24, "Container<i32> size");
        checkEq(containerI->align, 8, "Container<i32> align");
        const StructField* itemField = fieldNamed(*containerI, "Item");
        const StructField* lastField = fieldNamed(*containerI, "Last");
        check(itemField && itemField->offset == 0 &&
                  itemField->type == concreteEnumType(*optI32),
              "Container<i32>.Item references Option<i32> clone");
        check(lastField && lastField->offset == 8 &&
                  lastField->type == concreteEnumType(*resIS),
              "Container<i32>.Last references Result<i32, str> clone");
    }
    const StructDef* wrapStruct = plainStruct(program, "Wrap");
    check(wrapStruct != nullptr, "Wrap struct present");
    if (wrapStruct) {
        checkEq(wrapStruct->size, 12, "Wrap size");
        checkEq(wrapStruct->align, 4, "Wrap align");
        const StructField* oField = fieldNamed(*wrapStruct, "O");
        const StructField* nField = fieldNamed(*wrapStruct, "N");
        check(oField && oField->offset == 0 && oField->type == concreteEnumType(*optI32),
              "Wrap.O references concrete Option<i32>");
        check(nField && nField->offset == 8, "Wrap.N offset 8");
    }

    auto checkEnumAbi = [&](const EnumDef* def, std::uint32_t size, const std::string& label) {
        check(def != nullptr, label + " enum present");
        if (!def) return;
        const Type type = concreteEnumType(*def);
        checkSysV(abi::classifySysVAggregate(type, program), label + " Type SysV aggregate", size,
                  true, {}, 0, 0);
        checkSysV(abi::classifySysV(type, program), label + " Type SysV", size, true, {}, 0, 0);
        checkPayloadEnumWindows(abi::classifyWindowsAggregate(type, program),
                                label + " Type Windows aggregate", size);
        checkPayloadEnumWindows(abi::classifyWindows(type, program), label + " Type Windows", size);
    };
    checkEnumAbi(optI32, 8, "Option<i32>");
    checkEnumAbi(optI64, 16, "Option<i64>");
    checkEnumAbi(optStr, 16, "Option<str>");
    checkEnumAbi(optColor, 8, "Option<Color>");
    checkEnumAbi(optOpt, 12, "Option<Option<i32>>");
    checkEnumAbi(resIS, 16, "Result<i32, str>");
    checkEnumAbi(taggedI, 12, "Tagged<i32>");
    checkEnumAbi(holderI, 24, "Holder<i32>");
    if (containerI) expectSysV(program, containerI, 24, true, {}, 0, 0);
    if (wrapStruct) {
        expectSysV(program, wrapStruct, 12, true, {}, 0, 0);
        expectWindows(program, wrapStruct, 12);
    }

    auto bodyStmt = [](const Function* fn, std::size_t index) -> const Stmt* {
        if (!fn || !fn->body || index >= fn->body->stmts.size()) return nullptr;
        return fn->body->stmts[index].get();
    };

    const Function* unwrapOptFn = plainFunction(program, "UnwrapOpt");
    const Stmt* unwrapOptMatch = bodyStmt(unwrapOptFn, 0);
    check(unwrapOptMatch && unwrapOptMatch->kind == Stmt::Kind::Match,
          "UnwrapOpt match statement present");
    if (unwrapOptMatch && unwrapOptMatch->kind == Stmt::Kind::Match) {
        check(unwrapOptMatch->exhaustive, "UnwrapOpt match exhaustive");
        check(unwrapOptMatch->expr &&
                  unwrapOptMatch->expr->type == concreteEnumType(*optI32),
              "UnwrapOpt scrutinee is Option<i32>");
        checkEq(unwrapOptMatch->arms.size(), 2, "UnwrapOpt arm count");
        if (unwrapOptMatch->arms.size() == 2) {
            const MatchArm& noneArm = unwrapOptMatch->arms[0];
            check(noneArm.patterns.size() == 1, "UnwrapOpt None pattern count");
            if (noneArm.patterns.size() == 1) {
                checkPattern(noneArm.patterns[0], optI32->id, 0, 0, "Option.None", false, 0,
                             "UnwrapOpt None pattern");
            }
            const MatchArm& someArm = unwrapOptMatch->arms[1];
            check(someArm.patterns.size() == 1, "UnwrapOpt Some pattern count");
            if (someArm.patterns.size() == 1) {
                const Pattern& pat = someArm.patterns[0];
                checkPattern(pat, optI32->id, 1, 1, "Option.Some", true, 1,
                             "UnwrapOpt Some pattern");
                if (pat.bindings.size() == 1) {
                    check(pat.bindings[0].name == "v", "UnwrapOpt Some binding name");
                    check(pat.bindings[0].type == Type::I32, "UnwrapOpt Some binding type i32");
                }
            }
        }
    }

    const Function* unwrapStrFn = plainFunction(program, "UnwrapStr");
    const Stmt* unwrapStrReturn = bodyStmt(unwrapStrFn, 0);
    check(unwrapStrReturn && unwrapStrReturn->kind == Stmt::Kind::Return &&
              unwrapStrReturn->expr && unwrapStrReturn->expr->kind == Expr::Kind::Match,
          "UnwrapStr match expression present");
    if (unwrapStrReturn && unwrapStrReturn->expr &&
        unwrapStrReturn->expr->kind == Expr::Kind::Match) {
        const Expr& match = *unwrapStrReturn->expr;
        check(match.exhaustive, "UnwrapStr match exhaustive");
        check(match.type == Type::I32, "UnwrapStr match type i32");
        check(match.a && match.a->type == concreteEnumType(*optStr),
              "UnwrapStr scrutinee is Option<str>");
        checkEq(match.matchArms.size(), 2, "UnwrapStr match arm count");
        if (match.matchArms.size() == 2) {
            const MatchExprArm& noneArm = match.matchArms[0];
            checkEq(noneArm.patterns.size(), 1, "UnwrapStr None pattern count");
            if (!noneArm.patterns.empty()) {
                checkPattern(noneArm.patterns[0], optStr->id, 0, 0, "Option.None", false, 0,
                             "UnwrapStr None pattern");
            }
            const MatchExprArm& someArm = match.matchArms[1];
            checkEq(someArm.patterns.size(), 1, "UnwrapStr Some pattern count");
            if (!someArm.patterns.empty()) {
                const Pattern& pat = someArm.patterns[0];
                checkPattern(pat, optStr->id, 1, 1, "Option.Some", true, 1,
                             "UnwrapStr Some pattern");
                if (pat.bindings.size() == 1) {
                    check(pat.bindings[0].name == "s", "UnwrapStr Some binding name");
                    check(pat.bindings[0].type == Type::Str, "UnwrapStr Some binding type str");
                }
            }
        }
    }

    const Function* unwrapNestedFn = plainFunction(program, "UnwrapNested");
    const Stmt* nestedReturn = bodyStmt(unwrapNestedFn, 0);
    check(nestedReturn && nestedReturn->kind == Stmt::Kind::Return &&
              nestedReturn->expr && nestedReturn->expr->kind == Expr::Kind::Match,
          "UnwrapNested match expression present");
    if (nestedReturn && nestedReturn->expr &&
        nestedReturn->expr->kind == Expr::Kind::Match) {
        const Expr& outer = *nestedReturn->expr;
        check(outer.exhaustive, "UnwrapNested outer match exhaustive");
        check(outer.a && outer.a->type == concreteEnumType(*optOpt),
              "UnwrapNested outer scrutinee is Option<Option<i32>>");
        checkEq(outer.matchArms.size(), 2, "UnwrapNested outer arm count");
        if (outer.matchArms.size() == 2) {
            const MatchExprArm& someArm = outer.matchArms[1];
            check(someArm.patterns.size() == 1, "UnwrapNested outer Some pattern count");
            if (!someArm.patterns.empty()) {
                const Pattern& pat = someArm.patterns[0];
                checkPattern(pat, optOpt->id, 1, 1, "Option.Some", true, 1,
                             "UnwrapNested outer Some pattern");
                if (pat.bindings.size() == 1) {
                    check(pat.bindings[0].name == "inner",
                          "UnwrapNested outer binding name");
                    check(pat.bindings[0].type == concreteEnumType(*optI32),
                          "UnwrapNested outer binding type Option<i32>");
                }
            }
            check(someArm.body && someArm.body->kind == Expr::Kind::Match,
                  "UnwrapNested inner match expression present");
            if (someArm.body && someArm.body->kind == Expr::Kind::Match) {
                const Expr& inner = *someArm.body;
                check(inner.exhaustive, "UnwrapNested inner match exhaustive");
                check(inner.a && inner.a->type == concreteEnumType(*optI32),
                      "UnwrapNested inner scrutinee is Option<i32>");
                checkEq(inner.matchArms.size(), 2, "UnwrapNested inner arm count");
                if (inner.matchArms.size() == 2) {
                    const MatchExprArm& innerNone = inner.matchArms[0];
                    const MatchExprArm& innerSome = inner.matchArms[1];
                    checkEq(innerNone.patterns.size(), 1, "UnwrapNested inner None pattern count");
                    if (!innerNone.patterns.empty()) {
                        checkPattern(innerNone.patterns[0], optI32->id, 0, 0, "Option.None",
                                     false, 0, "UnwrapNested inner None pattern");
                    }
                    checkEq(innerSome.patterns.size(), 1, "UnwrapNested inner Some pattern count");
                    if (!innerSome.patterns.empty()) {
                        const Pattern& pat = innerSome.patterns[0];
                        checkPattern(pat, optI32->id, 1, 1, "Option.Some", true, 1,
                                     "UnwrapNested inner Some pattern");
                        if (pat.bindings.size() == 1) {
                            check(pat.bindings[0].type == Type::I32,
                                  "UnwrapNested inner binding type i32");
                        }
                    }
                }
            }
        }
    }

    const Function* scoreResultFn = plainFunction(program, "ScoreResult");
    const Stmt* resultMatch = bodyStmt(scoreResultFn, 0);
    check(resultMatch && resultMatch->kind == Stmt::Kind::Match,
          "ScoreResult match statement present");
    if (resultMatch && resultMatch->kind == Stmt::Kind::Match) {
        check(resultMatch->exhaustive, "ScoreResult match exhaustive");
        check(resultMatch->expr &&
                  resultMatch->expr->type == concreteEnumType(*resIS),
              "ScoreResult scrutinee is Result<i32, str>");
        checkEq(resultMatch->arms.size(), 2, "ScoreResult arm count");
        if (resultMatch->arms.size() == 2) {
            const MatchArm& okArm = resultMatch->arms[0];
            const MatchArm& errArm = resultMatch->arms[1];
            check(okArm.patterns.size() == 1 && errArm.patterns.size() == 1,
                  "ScoreResult pattern counts");
            if (okArm.patterns.size() == 1) {
                const Pattern& pat = okArm.patterns[0];
                checkPattern(pat, resIS->id, 0, 0, "Result.Ok", true, 1, "ScoreResult Ok pattern");
                if (pat.bindings.size() == 1) {
                    check(pat.bindings[0].type == Type::I32, "ScoreResult Ok binding i32");
                }
            }
            if (errArm.patterns.size() == 1) {
                const Pattern& pat = errArm.patterns[0];
                checkPattern(pat, resIS->id, 1, 1, "Result.Err", true, 1,
                             "ScoreResult Err pattern");
                if (pat.bindings.size() == 1) {
                    check(pat.bindings[0].type == Type::Str, "ScoreResult Err binding str");
                }
            }
        }
    }

    const Function* scoreTaggedFn = plainFunction(program, "ScoreTagged");
    const Stmt* taggedMatch = bodyStmt(scoreTaggedFn, 0);
    check(taggedMatch && taggedMatch->kind == Stmt::Kind::Match,
          "ScoreTagged match statement present");
    if (taggedMatch && taggedMatch->kind == Stmt::Kind::Match) {
        check(taggedMatch->exhaustive, "ScoreTagged match exhaustive");
        check(taggedMatch->expr && taggedMatch->expr->type == concreteEnumType(*taggedI),
              "ScoreTagged scrutinee is Tagged<i32>");
        checkEq(taggedMatch->arms.size(), 4, "ScoreTagged arm count");
        if (taggedMatch->arms.size() == 4) {
            check(taggedMatch->arms[0].patterns.size() == 1 &&
                      taggedMatch->arms[1].patterns.size() == 1 &&
                      taggedMatch->arms[2].patterns.size() == 1 &&
                      taggedMatch->arms[3].patterns.size() == 1,
                  "ScoreTagged pattern counts");
            if (taggedMatch->arms[0].patterns.size() == 1 &&
                taggedMatch->arms[1].patterns.size() == 1 &&
                taggedMatch->arms[2].patterns.size() == 1 &&
                taggedMatch->arms[3].patterns.size() == 1) {
                const Pattern& first = taggedMatch->arms[0].patterns[0];
                const Pattern& second = taggedMatch->arms[1].patterns[0];
                const Pattern& third = taggedMatch->arms[2].patterns[0];
                const Pattern& last = taggedMatch->arms[3].patterns[0];
                checkPattern(first, taggedI->id, 0, 10, "Tagged.First", true, 1,
                             "ScoreTagged First pattern");
                checkPattern(second, taggedI->id, 1, 11, "Tagged.Second", false, 0,
                             "ScoreTagged Second pattern");
                checkPattern(third, taggedI->id, 2, -3, "Tagged.Third", true, 2,
                             "ScoreTagged Third pattern");
                checkPattern(last, taggedI->id, 3, -2, "Tagged.Last", false, 0,
                             "ScoreTagged Last pattern");
                if (first.bindings.size() == 1) {
                    check(first.bindings[0].type == Type::I32, "Tagged.First binding i32");
                }
                if (third.bindings.size() == 2) {
                    check(third.bindings[0].type == Type::I32 &&
                              third.bindings[1].type == Type::I32,
                          "Tagged.Third bindings i32 and i32");
                }
            }
        }
    }

    const Function* scoreUnitFn = plainFunction(program, "ScoreUnit");
    const Stmt* unitMatch = bodyStmt(scoreUnitFn, 0);
    check(unitMatch && unitMatch->kind == Stmt::Kind::Match,
          "ScoreUnit match statement present");
    if (unitMatch && unitMatch->kind == Stmt::Kind::Match) {
        check(unitMatch->exhaustive, "ScoreUnit match exhaustive");
        check(unitMatch->expr && unitMatch->expr->type == concreteEnumType(*unitL),
              "ScoreUnit scrutinee is Unit<i64>");
        checkEq(unitMatch->arms.size(), 3, "ScoreUnit arm count");
        if (unitMatch->arms.size() == 3 &&
            unitMatch->arms[0].patterns.size() == 1 &&
            unitMatch->arms[1].patterns.size() == 1 &&
            unitMatch->arms[2].patterns.size() == 1) {
            checkPattern(unitMatch->arms[0].patterns[0], unitL->id, 0, 7, "Unit.A", false, 0,
                         "ScoreUnit A pattern");
            checkPattern(unitMatch->arms[1].patterns[0], unitL->id, 1, 8, "Unit.B", false, 0,
                         "ScoreUnit B pattern");
            checkPattern(unitMatch->arms[2].patterns[0], unitL->id, 2, -2, "Unit.C", false, 0,
                         "ScoreUnit C pattern");
        }
    }

    const Function* scorePairResultFn = plainFunction(program, "ScorePairResult");
    const Stmt* pairResultReturn = bodyStmt(scorePairResultFn, 0);
    check(pairResultReturn && pairResultReturn->kind == Stmt::Kind::Return &&
              pairResultReturn->expr && pairResultReturn->expr->kind == Expr::Kind::Match,
          "ScorePairResult match expression present");
    if (pairResultReturn && pairResultReturn->expr &&
        pairResultReturn->expr->kind == Expr::Kind::Match) {
        const Expr& match = *pairResultReturn->expr;
        check(match.exhaustive, "ScorePairResult match exhaustive");
        check(match.type == Type::I32, "ScorePairResult match type i32");
        check(match.a && match.a->type == concreteEnumType(*pairRes),
              "ScorePairResult scrutinee is PairResult<i32, str>");
        checkEq(match.matchArms.size(), 3, "ScorePairResult arm count");
        if (match.matchArms.size() == 3 &&
            match.matchArms[0].patterns.size() == 1 &&
            match.matchArms[1].patterns.size() == 1 &&
            match.matchArms[2].patterns.size() == 1) {
            const Pattern& bothPat = match.matchArms[0].patterns[0];
            const Pattern& onlyPat = match.matchArms[1].patterns[0];
            const Pattern& emptyPat = match.matchArms[2].patterns[0];
            checkPattern(bothPat, pairRes->id, 0, 0, "PairResult.Both", true, 2,
                         "ScorePairResult Both pattern");
            checkPattern(onlyPat, pairRes->id, 1, 1, "PairResult.Only", true, 1,
                         "ScorePairResult Only pattern");
            checkPattern(emptyPat, pairRes->id, 2, 2, "PairResult.Empty", false, 0,
                         "ScorePairResult Empty pattern");
            if (bothPat.bindings.size() == 2) {
                check(bothPat.bindings[0].type == Type::I32 &&
                          bothPat.bindings[1].type == Type::Str,
                      "PairResult.Both bindings i32 and str");
            }
            if (onlyPat.bindings.size() == 1) {
                check(onlyPat.bindings[0].type == Type::I32, "PairResult.Only binding i32");
            }
        }
    }

    const Function* scoreHolderFn = plainFunction(program, "ScoreHolder");
    const Stmt* holderReturn = bodyStmt(scoreHolderFn, 0);
    check(holderReturn && holderReturn->kind == Stmt::Kind::Return &&
              holderReturn->expr && holderReturn->expr->kind == Expr::Kind::Match,
          "ScoreHolder match expression present");
    if (holderReturn && holderReturn->expr &&
        holderReturn->expr->kind == Expr::Kind::Match) {
        const Expr& match = *holderReturn->expr;
        check(match.exhaustive, "ScoreHolder match exhaustive");
        check(match.a && match.a->type == concreteEnumType(*holderI),
              "ScoreHolder scrutinee is Holder<i32>");
        checkEq(match.matchArms.size(), 2, "ScoreHolder arm count");
        if (match.matchArms.size() == 2 &&
            match.matchArms[0].patterns.size() == 1 &&
            match.matchArms[1].patterns.size() == 1) {
            const Pattern& hPat = match.matchArms[0].patterns[0];
            const Pattern& pPat = match.matchArms[1].patterns[0];
            checkPattern(hPat, holderI->id, 0, 0, "Holder.H", true, 1, "ScoreHolder H pattern");
            checkPattern(pPat, holderI->id, 1, 1, "Holder.P", true, 1, "ScoreHolder P pattern");
            if (hPat.bindings.size() == 1 && box32) {
                check(hPat.bindings[0].type.kind == Type::Kind::Struct &&
                          hPat.bindings[0].type.structId == box32->id,
                      "Holder.H binding type Box<i32>");
            }
            if (pPat.bindings.size() == 1 && pairIS) {
                check(pPat.bindings[0].type.kind == Type::Kind::Struct &&
                          pPat.bindings[0].type.structId == pairIS->id,
                      "Holder.P binding type Pair<i32, str>");
            }
        }
    }

    Diagnostics multiDiags;
    Program multi = analyzeFiles(
        {"namespace Lib; public enum Option<T> { None, Some(T) } public enum Result<T, E> { Ok(T), Err(E) }",
         "namespace App; using Lib; using std; "
         "private i32 Unwrap(Option<i32> o) { match (o) { Option.None => { return 0; } Option.Some(v) => { return v; } } return -1; } "
         "public i32 Main() { Option<str> s = Option.Some(\"xy\"); Result<i32, str> r = Result::<i32, str>.Ok(1); "
         "return Unwrap(Option::<i32>.Some(2)) + Str.Length(match (s) { Option.None => \"\", Option.Some(v) => v, }) + "
         "match (r) { Result.Ok(v) => v, Result.Err(e) => 0, }; }"},
        multiDiags);
    check(!multiDiags.hasErrors(), "generic enum multi-file source should analyze cleanly");
    if (!multiDiags.hasErrors()) {
        check(concreteEnum(multi, "Option", {"i32"}) != nullptr,
              "multi-file Option<i32> instance present");
        check(concreteEnum(multi, "Option", {"str"}) != nullptr,
              "multi-file Option<str> instance present");
        check(concreteEnum(multi, "Result", {"i32", "str"}) != nullptr,
              "multi-file Result<i32, str> instance present");
    }
}

void testGenericEnumDiagnostics() {
    expectCode("generic enum duplicate type parameter",
               "namespace B; public enum Option<T, T> { None, Some(T) } public i32 Main() => 0;",
               "E0501");
    expectCode("generic enum builtin type parameter",
               "namespace B; public enum Option<i32> { None, Some(i32) } public i32 Main() => 0;",
               "E0501");
    expectCode("generic enum self-named type parameter",
               "namespace B; public enum Option<Option> { None, Some(i32) } public i32 Main() => 0;",
               "E0501");
    expectCode("generic enum missing type arguments",
               "namespace B; public enum Option<T> { None, Some(T) } public i32 Main() { Option x = Option::<i32>.None; return 0; }",
               "E0502");
    expectCode("generic enum extra type arguments",
               "namespace B; public enum Option<T> { None, Some(T) } public i32 Main() { Option<i32, i64> x = Option::<i32, i64>.None; return 0; }",
               "E0502");
    expectCode("generic enum explicit path wrong arity",
               "namespace B; public enum Option<T> { None, Some(T) } public i32 Main() { Option<i32> x = Option::<i32, i64>.None; return 0; }",
               "E0502");
    expectCode("non-generic enum type arguments",
               "namespace B; public enum Color { Red } public i32 Main() { Color<i32> c = Color.Red; return 0; }",
               "E0502");
    expectCode("non-generic enum explicit path arguments",
               "namespace B; public enum Color { Red } public i32 Main() { Color c = Color::<i32>.Red; return 0; }",
               "E0502");
    expectCode("generic enum void type argument",
               "namespace B; public enum Option<T> { None, Some(T) } public i32 Main() { Option<void> x = Option::<void>.None; return 0; }",
               "E0503");
    expectCode("generic enum buffer type argument",
               "namespace B; public enum Option<T> { None, Some(T) } public i32 Main() { Option<buffer> x = Option::<buffer>.None; return 0; }",
               "E0503");
    expectCode("generic enum inferred void type argument",
               "namespace B; public enum Option<T> { None, Some(T) } public void Noop() {} public i32 Main() { Option<i32> x = Option.Some(Noop()); return 0; }",
               "E0503");
    expectCode("generic enum payloadless inference",
               "namespace B; public enum Option<T> { None, Some(T) } public i32 Main() { Option<i32> x = Option.None; return 0; }",
               "E0504");
    expectCode("generic enum partial payload inference",
               "namespace B; public enum Result<T, E> { Ok(T), Err(E) } public i32 Main() { Result<i32, str> r = Result.Ok(1); return 0; }",
               "E0504");
    expectCode("generic enum payloadless variant requires explicit arguments",
               "namespace B; public enum Tagged<T> { First(T), Second } public i32 Main() { Tagged<i32> t = Tagged.Second; return 0; }",
               "E0504");
    expectCode("generic enum conflicting payload inference",
               "namespace B; public enum Both<T> { Pair(T, T), One(T) } public i32 Main() { Both<i32> b = Both.Pair(1, 2 as i64); return 0; }",
               "E0505");
    expectCode("generic enum nested pattern inference conflict",
               "namespace B; public struct Box<T> { public T V; } public enum Holder<T> { H(Box<T>), N } public i32 Main() { Holder<i32> h = Holder.H(5); return 0; }",
               "E0505");
    expectCode("generic enum direct payload cycle",
               "namespace B; public enum List<T> { Nil, Cons(T, List<T>) } public i32 Main() { List<i32> l = List::<i32>.Nil; return 0; }",
               "E0506");
    expectCode("generic enum growing payload cycle",
               "namespace B; public struct Box<T> { public T V; } public enum Grow<T> { More(Grow<Box<T>>), End } public i32 Main() { Grow<i32> g = Grow::<i32>.End; return 0; }",
               "E0506");
    expectCode("generic enum mutual payload cycle",
               "namespace B; public enum A<T> { X(B<T>), N } public enum B<T> { Y(A<T>), N } public i32 Main() { A<i32> a = A::<i32>.N; return 0; }",
               "E0506");
    expectCode("generic enum payload wrapper cycle",
               "namespace B; public struct Box<T> { public T V; } public enum Node<T> { Leaf, Branch(Box<Node<T>>) } public i32 Main() { Node<i32> n = Node::<i32>.Leaf; return 0; }",
               "E0506");
    expectCode("generic struct wrapping generic enum cycle",
               "namespace B; public enum Option<T> { None, Some(T) } public struct Node<T> { public T V; public Option<Node<T>> Next; } public i32 Main() { Node<i32> n = Node::<i32>(1, Option::<Node<i32>>.None); return 0; }",
               "E0506");
    expectCode("generic enum export parameter",
               "namespace B; public enum Option<T> { None, Some(T) } export public i32 Take(Option<i32> o) => 1; public i32 Main() => 0;",
               "E0507");
    expectCode("generic enum export return",
               "namespace B; public enum Option<T> { None, Some(T) } export public Option<i32> Make() { return Option::<i32>.None; } public i32 Main() => 0;",
               "E0507");
    expectCode("generic enum extern parameter",
               "namespace B; public enum Option<T> { None, Some(T) } extern(\"libc.so.6\", \"ucrtbase.dll\") void Use(Option<i32> o); public i32 Main() => 0;",
               "E0507");
    expectCode("generic enum extern return",
               "namespace B; public enum Option<T> { None, Some(T) } extern(\"libc.so.6\", \"ucrtbase.dll\") Option<i32> Make(); public i32 Main() => 0;",
               "E0507");
    expectCode("generic enum transitive export struct",
               "namespace B; public enum Option<T> { None, Some(T) } public struct Holder { public Option<i32> O; public i32 N; } export public i32 Take(Holder h) => h.N; public i32 Main() => 0;",
               "E0507");
    expectCode("generic enum transitive extern enum",
               "namespace B; public enum Option<T> { None, Some(T) } public enum Wrap { A(Option<i32>), B } extern(\"libc.so.6\", \"ucrtbase.dll\") void Use(Wrap w); public i32 Main() => 0;",
               "E0507");
    expectCode("generic enum transitive export generic struct",
               "namespace B; public enum Option<T> { None, Some(T) } public struct Holder<T> { public Option<T> O; public i32 N; } export public i32 Take(Holder<i32> h) => h.N; public i32 Main() => 0;",
               "E0507");
    expectCode("generic enum direct constructor call",
               "namespace B; public enum Option<T> { None, Some(T) } public i32 Main() { Option(1); return 0; }",
               "E0416");
    expectCode("generic enum turbofish direct constructor call",
               "namespace B; public enum Option<T> { None, Some(T) } public i32 Main() { Option::<i32>(1); return 0; }",
               "E0416");
    expectCode("generic enum unit variant call rejected",
               "namespace B; public enum Option<T> { None, Some(T) } public i32 Main() { Option<i32> o = Option::<i32>.None(); return 0; }",
               "E0429");
    expectCode("generic enum payload binding arity",
               "namespace B; public enum Option<T> { None, Some(T) } public i32 Main() { Option<i32> o = Option::<i32>.Some(1); return match (o) { Option.None => 0, Option.Some(a, b) => a + b, }; }",
               "E0429");
    expectCode("generic enum nonexhaustive match",
               "namespace B; public enum Option<T> { None, Some(T) } public i32 Main() { Option<i32> o = Option::<i32>.Some(1); return match (o) { Option.Some(v) => v, }; }",
               "E0423");
    expectCode("generic enum unknown method rejected",
               "namespace B; public enum Option<T> { None, Some(T) } public i32 Main() { Option<i32> o = Option::<i32>.None; return o.Unwrap(); }",
               "E0403");
    expectCode("generic enum buffer payload template",
               "namespace B; public enum Bad<T> { V(buffer), O(T) } public i32 Main() => 0;",
               "E0426");

    {
        Diagnostics diags;
        analyze("namespace B; public enum Option<T> { None, Some(T) } public i32 Main() { Option<i32> x = Option.None; return 0; }",
                diags);
        check(hasCode(diags, "E0504"), "generic enum payloadless inference reports E0504");
        check(hasMessageContaining(diags, "cannot infer type parameter 'T'"),
              "generic enum E0504 message names T");
    }
    {
        Diagnostics diags;
        analyze("namespace B; public enum Option<T> { None, Some(T) } export public Option<i32> Make() { return Option::<i32>.None; } public i32 Main() => 0;",
                diags);
        check(hasCode(diags, "E0507"), "generic enum export return reports E0507");
        check(hasMessageContaining(diags, "cannot return generic-derived type 'Option<i32>'"),
              "generic enum E0507 message names generic-derived type");
    }
}

void testGenericEnumCodegenSymbols() {
    const std::string source = R"(
namespace G2C;
using std;
public enum Option<T> { None, Some(T) }
public enum Result<T, E> { Ok(T), Err(E) }
public enum Unused<T> { X(T), Y }
public struct Container<T> { public Option<T> Item; }
private T Unwrap<T>(Option<T> o, T fallback) {
    match (o) {
        Option.None => { return fallback; }
        Option.Some(v) => { return v; }
    }
    return fallback;
}
private i64 Dead(i64 x) {
    Option<i64> o = Option::<i64>.Some(x);
    return match (o) {
        Option.None => 0 as i64,
        Option.Some(v) => v,
    };
}
public i32 Main() {
    Option<i32> o = Option.Some(7);
    Container<i32> c = Container::<i32>(o);
    return Unwrap(c.Item, 0);
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "generic enum codegen source should analyze cleanly");
    if (diags.hasErrors()) {
        for (const auto& d : diags.items()) std::cerr << "  " << d.code << ": " << d.message << '\n';
        return;
    }
    check(concreteEnum(program, "Option", {"i32"}) != nullptr,
          "reachable Option<i32> clone exists before codegen");
    check(concreteEnum(program, "Option", {"i64"}) != nullptr,
          "unreachable concrete function still instantiates Option<i64> before codegen");
    check(concreteEnum(program, "Unused", {"i32"}) == nullptr,
          "unused generic enum template is never cloned");
    check(concreteEnum(program, "Result", {"i32", "str"}) == nullptr,
          "unused Result template is never cloned");

    for (Target target : {Target::LinuxX64, Target::WindowsX64}) {
        const std::string targetName = target == Target::LinuxX64 ? "linux" : "windows";
        Diagnostics codegenDiags;
        Codegen codegen(program, codegenDiags, target, false);
        const MachineModule module = codegen.generate();
        check(!codegenDiags.hasErrors(), "generic enum codegen clean on " + targetName);
        std::set<std::string> symbols;
        for (const auto& symbol : module.symbols) symbols.insert(symbol.name);
        check(symbols.count("G2C.Main") == 1, targetName + " Main symbol emitted");
        check(symbols.count("G2C.Unwrap$g1$I") == 1,
              targetName + " reachable generic function symbol emitted");
        check(symbols.count("G2C.Dead") == 0, targetName + " dead function symbol absent");
        for (const auto& name : symbols) {
            check(name.find("Option") == std::string::npos &&
                      name.find("Result") == std::string::npos &&
                      name.find("Container") == std::string::npos &&
                      name.find("Unused") == std::string::npos,
                  targetName + " generic enum template has no emitted symbol: " + name);
        }
    }

    const std::string sharedSource = R"(
namespace G2Shared;
using std;
public enum Option<T> { None, Some(T) }
public enum Result<T, E> { Ok(T), Err(E) }
private T Unwrap<T>(Option<T> o, T fallback) {
    match (o) {
        Option.None => { return fallback; }
        Option.Some(v) => { return v; }
    }
    return fallback;
}
export i32 EnumApi(i32 x) {
    Option<i32> o = Option::<i32>.Some(x);
    Result<i32, str> r = Result::<i32, str>.Ok(Unwrap(o, 0));
    return match (r) {
        Result.Ok(v) => v + 1,
        Result.Err(t) => 0 - Str.Length(t),
    };
}
public i32 Main() => 0;
)";
    Diagnostics sharedDiags;
    Program sharedProgram = analyze(sharedSource, sharedDiags);
    check(!sharedDiags.hasErrors(), "generic enum shared wrapper source should analyze cleanly");
    if (sharedDiags.hasErrors()) {
        for (const auto& d : sharedDiags.items()) std::cerr << "  " << d.code << ": " << d.message << '\n';
        return;
    }
    Diagnostics sharedCodegenDiags;
    Codegen sharedCodegen(sharedProgram, sharedCodegenDiags, Target::LinuxX64, true);
    const MachineModule sharedModule = sharedCodegen.generate();
    check(!sharedCodegenDiags.hasErrors(), "generic enum shared wrapper codegen clean");
    checkEq(sharedModule.exports.size(), 1, "shared wrapper exports one symbol");
    if (sharedModule.exports.size() == 1) {
        check(sharedModule.exports[0].name == "EnumApi",
              "shared wrapper only exports plain wrapper name");
    }
    std::set<std::string> sharedSymbols;
    for (const auto& symbol : sharedModule.symbols) sharedSymbols.insert(symbol.name);
    check(sharedSymbols.count("G2Shared.EnumApi") == 1,
          "shared wrapper symbol emitted");
    check(sharedSymbols.count("G2Shared.Unwrap$g1$I") == 1,
          "shared wrapper internal generic function emitted");
    check(sharedSymbols.count("G2Shared.Main") == 0,
          "shared wrapper does not emit concrete Main");
    for (const auto& name : sharedSymbols) {
        check(name.find("Option") == std::string::npos &&
                  name.find("Result") == std::string::npos,
              "shared wrapper has no generic enum symbol: " + name);
    }
}

void testGenericEnumReviewRegressions() {
    expectCode("orphan generic enum cycle through unused struct signature", R"(
namespace B;
public struct Tag<U> { public i32 X; }
public enum Loop<T> { V(Loop<T>), None }
public struct Outer<T> { public Tag<Loop<T>> Value; }
private i32 Unused(Outer<i32> v) => 0;
public i32 Main() => 0;
)",
               "E0506");
    expectCode("orphan generic struct cycle through unused enum signature", R"(
namespace B;
public struct Tag<U> { public i32 X; }
public struct Loop<T> { public T V; public Loop<T> Next; }
public enum Outer<T> { V(Tag<Loop<T>>), None }
private i32 Unused(Outer<i32> v) => 0;
public i32 Main() => 0;
)",
               "E0506");
    expectClean("finite phantom generic enum and struct controls in unused signatures", R"(
namespace B;
public struct Tag<U> { public i32 X; }
public enum Inner<T> { V(T), None }
public struct InnerStruct<T> { public T V; }
public struct StructOuter<T> { public Tag<Inner<T>> Value; }
public enum EnumOuter<T> { V(Tag<InnerStruct<T>>), None }
public struct Phantom<U> { public i32 X; }
public enum PhantomEnum<T> { V(Phantom<PhantomEnum<T>>), None }
private i32 UnusedStruct(StructOuter<i32> v) => 0;
private i32 UnusedEnum(EnumOuter<i32> v) => 0;
private i32 UnusedPhantom(PhantomEnum<i32> v) => 0;
public i32 Main() => 0;
)");

    expectFileCode("imported generic enum template and concrete enum ambiguous A then B",
                   {"namespace A; public enum Color<T> { Red }",
                    "namespace B; public enum Color { Red }",
                    "namespace C; using A; using B; public i32 Main() { return Color.Red == Color.Red ? 1 : 0; }"},
                   "E0332");
    expectFileCode("imported concrete enum and generic enum template ambiguous B then A",
                   {"namespace A; public enum Color<T> { Red }",
                    "namespace B; public enum Color { Red }",
                    "namespace C; using B; using A; public i32 Main() { return Color.Red == Color.Red ? 1 : 0; }"},
                   "E0332");
    expectFileClean("concrete enum import without generic template unambiguous",
                    {"namespace A; public enum Color<T> { Red }",
                     "namespace B; public enum Color { Red }",
                     "namespace C; using B; public i32 Main() { return Color.Red == Color.Red ? 1 : 0; }"});

    expectCode("duplicate type arguments on qualified generic enum variant call",
               "namespace B; public enum Option<T> { None, Some(T) } public i32 Main() { Option<i64> o = Option::<i32>.Some::<i64>(41); return 0; }",
               "E0502");
    expectCode("misplaced type arguments on qualified generic enum variant call",
               "namespace B; public enum Option<T> { None, Some(T) } public i32 Main() { Option<i64> o = Option.Some::<i64>(41); return 0; }",
               "E0502");
    expectCode("duplicate type arguments on bare generic enum variant",
               "namespace B; public enum Option<T> { None, Some(T) } public i32 Main() { Option<i64> o = Option::<i32>.None::<i64>; return 0; }",
               "E0502");
    expectCode("misplaced type arguments on bare generic enum variant",
               "namespace B; public enum Option<T> { None, Some(T) } public i32 Main() { Option<i64> o = Option.None::<i64>; return 0; }",
               "E0502");
    expectClean("qualified generic enum variant argument controls", R"(
namespace B;
public enum Option<T> { None, Some(T) }
public i32 Main() {
    Option<i32> a = Option::<i32>.Some(41);
    Option<i32> b = Option::<i32>.None;
    Option<i32> c = Option.Some(41);
    Option<i32> d = B.Option::<i32>.Some(42);
    Option<i32> e = B.Option::<i32>.None;
    return 0;
}
)");
    expectCode("namespace-carried type arguments on bare generic enum variant",
               "namespace B; public enum Option<T> { None, Some(T) } public i32 Main() { Option<i32> o = B::<i32>.Option.None; return 0; }",
               "E0502");
    expectCode("namespace-carried type arguments on qualified generic enum variant call",
               "namespace B; public enum Option<T> { None, Some(T) } public i32 Main() { Option<i32> o = B::<i32>.Option.Some(41); return 0; }",
               "E0502");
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
        if (!arg) continue;
        if (const Expr* found = findGuardVar(*arg, name)) return found;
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

void testMatchGuardClones() {
    const std::string source = R"(
namespace GGuards;
using std;
public enum Option<T> { None, Some(T) }
public enum Result<T, E> { Ok(T), Err(E) }
public struct Box<T> {
    public T Value;
    public i32 Score(Option<T> o, bool flag) => match (o) {
        Option.Some(v) if flag && v == Value => 10,
        Option.Some(v) if flag => 20,
        Option.Some(v) => 30,
        Option.None => 0,
    };
    public i32 ErrText(Result<T, str> r) => match (r) {
        Result.Err(e) if Str.Length(e) > 0 => 10,
        Result.Err(e) => 20,
        Result.Ok(v) => 30,
    };
}
private i32 ScoreOpt<T>(Option<T> o, T fallback, bool flag) => match (o) {
    Option.Some(v) if flag && v == fallback => 10,
    Option.Some(v) => 20,
    Option.None => 30,
};
private i32 ScoreEither<T, E>(Result<T, E> r, bool flag) => match (r) {
    Result.Ok(v) if flag && v == v => 1,
    Result.Ok(v) => 2,
    Result.Err(e) if flag && e == e => 3,
    Result.Err(e) => 4,
};
private i32 ScoreErr<T>(Result<T, i32> r, bool flag) => match (r) {
    Result.Err(e) if flag && e > 0 => 10,
    Result.Err(e) => 20,
    Result.Ok(v) => 30,
};
public i32 Main() {
    Box<i32> bi = Box::<i32>(5);
    Box<str> bs = Box::<str>("x");
    Option<i32> oi = Option.Some(5);
    Option<str> os = Option.Some("y");
    Result<i32, str> ris = Result::<i32, str>.Ok(3);
    Result<str, str> rss = Result::<str, str>.Err("ab");
    Result<i32, i32> rii = Result::<i32, i32>.Ok(3);
    Result<str, i32> rsi = Result::<str, i32>.Err(4);
    return bi.Score(oi, true) + bs.Score(os, false) + bi.ErrText(ris) + bs.ErrText(rss) +
           ScoreOpt(oi, 5, true) + ScoreOpt(os, "y", true) +
           ScoreEither(ris, true) + ScoreEither(rss, false) + ScoreEither(rsi, true) +
           ScoreErr(rii, true) + ScoreErr(rsi, false);
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "generic guarded match source should analyze cleanly");
    if (diags.hasErrors()) {
        for (const auto& d : diags.items()) std::cerr << "  " << d.code << ": " << d.message << '\n';
        return;
    }

    const StructDef* boxTemplate = templateStruct(program, "Box");
    const Function* scoreTemplate = nullptr;
    const Function* textTemplate = nullptr;
    if (boxTemplate) {
        for (const auto& method : boxTemplate->methods) {
            if (!method) continue;
            if (method->name == "Score") scoreTemplate = method.get();
            if (method->name == "ErrText") textTemplate = method.get();
        }
    }
    const Expr* templateScoreMatch = returnedMatchInFunction(scoreTemplate);
    const Expr* templateTextMatch = returnedMatchInFunction(textTemplate);
    check(templateScoreMatch && templateScoreMatch->matchArms.size() == 4 &&
              templateScoreMatch->matchArms[0].guard,
          "generic struct method template retains guard");
    check(templateTextMatch && templateTextMatch->matchArms.size() == 3 &&
              templateTextMatch->matchArms[0].guard,
          "generic struct method template retains second guard");

    const StructDef* boxI = concreteStruct(program, "Box", {"i32"});
    const StructDef* boxS = concreteStruct(program, "Box", {"str"});
    check(boxI && boxS, "generic Box clones present");
    if (boxI && boxS) {
        const Function* scoreI = methodClone(program, boxI->id, "Score");
        const Function* scoreS = methodClone(program, boxS->id, "Score");
        const Function* textI = methodClone(program, boxI->id, "ErrText");
        const Function* textS = methodClone(program, boxS->id, "ErrText");
        const Expr* matchI = returnedMatchInFunction(scoreI);
        const Expr* matchS = returnedMatchInFunction(scoreS);
        const Expr* textMatchI = returnedMatchInFunction(textI);
        const Expr* textMatchS = returnedMatchInFunction(textS);
        check(matchI && matchI->matchArms.size() == 4 && matchI->matchArms[0].guard,
              "Box<i32>.Score clone keeps guard");
        check(matchS && matchS->matchArms.size() == 4 && matchS->matchArms[0].guard,
              "Box<str>.Score clone keeps guard");
        check(textMatchI && textMatchI->matchArms[0].guard,
              "Box<i32>.ErrText clone keeps guard");
        check(textMatchS && textMatchS->matchArms[0].guard,
              "Box<str>.ErrText clone keeps guard");
        if (matchI && matchS && matchI->matchArms[0].guard && matchS->matchArms[0].guard) {
            const Expr* vI = findGuardVar(*matchI->matchArms[0].guard, "v");
            const Expr* vS = findGuardVar(*matchS->matchArms[0].guard, "v");
            check(vI && vI->type == Type::I32,
                  "Box<i32>.Score guard binding substituted to i32");
            check(vS && vS->type == Type::Str,
                  "Box<str>.Score guard binding substituted to str");
            check(matchI->matchArms[0].guard.get() != matchS->matchArms[0].guard.get(),
                  "Box method guard clones are independent copies");
            if (templateScoreMatch && templateScoreMatch->matchArms[0].guard) {
                check(matchI->matchArms[0].guard.get() !=
                          templateScoreMatch->matchArms[0].guard.get() &&
                          matchS->matchArms[0].guard.get() !=
                          templateScoreMatch->matchArms[0].guard.get(),
                      "Box method guard clones do not alias template guard");
            }
        }
        if (textMatchI && textMatchS && textMatchI->matchArms[0].guard &&
            textMatchS->matchArms[0].guard && templateTextMatch &&
            templateTextMatch->matchArms[0].guard) {
            const Expr* eI = findGuardVar(*textMatchI->matchArms[0].guard, "e");
            const Expr* eS = findGuardVar(*textMatchS->matchArms[0].guard, "e");
            check(eI && eI->type == Type::Str && eS && eS->type == Type::Str,
                  "Box.ErrText guard binding resolves str");
            check(textMatchI->matchArms[0].guard.get() !=
                      templateTextMatch->matchArms[0].guard.get(),
                  "Box.ErrText guard clone does not alias template");
        }
    }

    const Function* optTemplate = nullptr;
    for (const auto& fn : program.functionTemplates) {
        if (fn && fn->name == "ScoreOpt") optTemplate = fn.get();
    }
    const Expr* optTemplateMatch = returnedMatchInFunction(optTemplate);
    check(optTemplateMatch && optTemplateMatch->matchArms[0].guard,
          "generic function ScoreOpt template retains guard");
    const Function* optI = concreteFunction(program, "ScoreOpt", {"i32"});
    const Function* optS = concreteFunction(program, "ScoreOpt", {"str"});
    const Expr* optIMatch = returnedMatchInFunction(optI);
    const Expr* optSMatch = returnedMatchInFunction(optS);
    check(optIMatch && optIMatch->matchArms[0].guard &&
              optSMatch && optSMatch->matchArms[0].guard,
          "generic ScoreOpt clones retain guards");
    if (optIMatch && optSMatch && optIMatch->matchArms[0].guard &&
        optSMatch->matchArms[0].guard) {
        const Expr* vI = findGuardVar(*optIMatch->matchArms[0].guard, "v");
        const Expr* vS = findGuardVar(*optSMatch->matchArms[0].guard, "v");
        check(vI && vI->type == Type::I32, "ScoreOpt<i32> guard binding i32");
        check(vS && vS->type == Type::Str, "ScoreOpt<str> guard binding str");
        check(optIMatch->matchArms[0].guard.get() != optSMatch->matchArms[0].guard.get(),
              "generic function guard clones are independent");
        if (optTemplateMatch && optTemplateMatch->matchArms[0].guard) {
            check(optIMatch->matchArms[0].guard.get() !=
                      optTemplateMatch->matchArms[0].guard.get(),
                  "ScoreOpt guard clone does not alias template");
        }
    }

    const Function* eitherIS = concreteFunction(program, "ScoreEither", {"i32", "str"});
    const Function* eitherSI = concreteFunction(program, "ScoreEither", {"str", "i32"});
    const Expr* eitherISMatch = returnedMatchInFunction(eitherIS);
    const Expr* eitherSIMatch = returnedMatchInFunction(eitherSI);
    check(eitherISMatch && eitherISMatch->matchArms.size() == 4 &&
              eitherISMatch->matchArms[0].guard && eitherISMatch->matchArms[2].guard,
          "ScoreEither<i32, str> guards present");
    check(eitherSIMatch && eitherSIMatch->matchArms.size() == 4 &&
              eitherSIMatch->matchArms[0].guard && eitherSIMatch->matchArms[2].guard,
          "ScoreEither<str, i32> guards present");
    if (eitherISMatch && eitherSIMatch &&
        eitherISMatch->matchArms[0].guard && eitherISMatch->matchArms[2].guard &&
        eitherSIMatch->matchArms[0].guard && eitherSIMatch->matchArms[2].guard) {
        const Expr* okIS = findGuardVar(*eitherISMatch->matchArms[0].guard, "v");
        const Expr* errIS = findGuardVar(*eitherISMatch->matchArms[2].guard, "e");
        const Expr* okSI = findGuardVar(*eitherSIMatch->matchArms[0].guard, "v");
        const Expr* errSI = findGuardVar(*eitherSIMatch->matchArms[2].guard, "e");
        check(okIS && okIS->type == Type::I32 && errIS && errIS->type == Type::Str,
              "Result<i32, str> guard substitutions");
        check(okSI && okSI->type == Type::Str && errSI && errSI->type == Type::I32,
              "Result<str, i32> guard substitutions");
    }

    const Function* errS = concreteFunction(program, "ScoreErr", {"str"});
    const Expr* errSMatch = returnedMatchInFunction(errS);
    check(errSMatch && errSMatch->matchArms[0].guard,
          "ScoreErr<str> clone keeps guard");
    if (errSMatch && errSMatch->matchArms[0].guard) {
        const Expr* e = findGuardVar(*errSMatch->matchArms[0].guard, "e");
        check(e && e->type == Type::I32, "ScoreErr<str> guard error binding stays i32");
    }

    expectCode("generic guard non-bool re-checked after substitution", R"(
namespace Bad;
using std;
public enum Option<T> { None, Some(T) }
private i32 Bad<T>(Option<T> o) => match (o) {
    Option.Some(v) if v => 1,
    Option.Some(v) => 2,
    Option.None => 3,
};
public i32 Main() {
    Option<i32> o = Option::<i32>.Some(1);
    return Bad(o);
}
)",
               "E0310");
    expectClean("generic guard bool accepted after bool substitution", R"(
namespace Good;
using std;
public enum Option<T> { None, Some(T) }
private i32 Gate<T>(Option<T> o) => match (o) {
    Option.Some(v) if v => 1,
    Option.Some(v) => 2,
    Option.None => 3,
};
public i32 Main() {
    Option<bool> o = Option::<bool>.Some(true);
    return Gate(o);
}
)");
    expectCode("generic guarded match non-exhaustiveness", R"(
namespace Bad;
using std;
public enum Option<T> { None, Some(T) }
private i32 Score<T>(Option<T> o) => match (o) {
    Option.Some(v) if true => 1,
    Option.None => 0,
};
public i32 Main() {
    Option<i32> o = Option::<i32>.Some(1);
    return Score(o);
}
)",
               "E0423");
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

void testGenericEnumMethods() {
    const std::string source = R"(
namespace GEM;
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
    check(!diags.hasErrors(), "generic enum methods source should analyze cleanly");
    if (diags.hasErrors()) {
        for (const auto& d : diags.items()) std::cerr << "  " << d.code << ": " << d.message << '\n';
        return;
    }
    auto functionIndex = [&](const Function* target) -> int {
        for (std::size_t i = 0; i < program.functions.size(); ++i) {
            if (program.functions[i].get() == target) return static_cast<int>(i);
        }
        return -1;
    };

    const EnumDef* optTmpl = templateEnum(program, "Option");
    const EnumDef* optI = concreteEnum(program, "Option", {"i32"});
    const EnumDef* optS = concreteEnum(program, "Option", {"str"});
    const EnumDef* optI64 = concreteEnum(program, "Option", {"i64"});
    const EnumDef* optBox = concreteEnum(program, "Option", {"Box<i32>"});
    const EnumDef* resIS = concreteEnum(program, "Result", {"i32", "str"});
    const EnumDef* unitI = concreteEnum(program, "Unit", {"i32"});
    check(optTmpl && optI && optS && optI64 && optBox && resIS && unitI,
          "generic enum method concrete instances present");
    if (!(optTmpl && optI && optS && optI64 && optBox && resIS && unitI)) return;

    check(optI->typeParams.empty() && optI->methods.empty(),
          "concrete enum method clone storage cleared");
    const Function* tmplScore = nullptr;
    const Function* tmplUnwrap = nullptr;
    const Function* tmplUnused = nullptr;
    for (const auto& method : optTmpl->methods) {
        if (!method) continue;
        if (method->name == "Score") tmplScore = method.get();
        if (method->name == "UnwrapOr") tmplUnwrap = method.get();
        if (method->name == "Unused") tmplUnused = method.get();
    }
    check(tmplScore && tmplUnwrap && tmplUnused, "Option template retains method templates");
    if (tmplUnwrap) {
        check(tmplUnwrap->isMethod && tmplUnwrap->ownerIsEnum,
              "Option template method enum owner flags");
        check(tmplUnwrap->ownerName == "Option" && tmplUnwrap->ownerTemplateIndex >= 0,
              "Option template method owner metadata");
    }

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
            "Option<i32>.UnwrapOr cached once");
    checkEq(countMethodClones(program, optI->id, "Twice"), 1, "Option<i32>.Twice cached once");
    checkEq(countMethodClones(program, optI->id, "Fact"), 1, "Option<i32>.Fact cached once");

    check(unwrapI->linkName() == "GEM.Option$g1$I$UnwrapOr", "Option<i32>.UnwrapOr link name");
    check(unwrapS->linkName() == "GEM.Option$g1$S$UnwrapOr", "Option<str>.UnwrapOr link name");
    check(unwrapI64->linkName() == "GEM.Option$g1$L$UnwrapOr", "Option<i64>.UnwrapOr link name");
    check(resOrElse->linkName() == "GEM.Result$g2$IS$OrElse", "Result<i32,str>.OrElse link name");
    check(unitIsA->linkName() == "GEM.Unit$g1$I$IsA", "Unit<i32>.IsA link name");
    check(wrapBoxI->linkName() == "GEM.Option$g1$I$WrapBox",
          "Option<i32>.WrapBox link name");
    check(optBox != nullptr, "Option<Box<i32>> concrete instance present");
    check(functionByLinkName(program, "GEM.Option$g1$I$UnwrapOr") == unwrapI,
          "link name resolves Option<i32>.UnwrapOr clone");
    check(functionByLinkName(program, "GEM.Result$g2$IS$OrElse") == resOrElse,
          "link name resolves Result<i32,str>.OrElse clone");

    check(unwrapI->isMethod && unwrapI->ownerIsEnum && !unwrapI->mutatesReceiver,
          "Option<i32>.UnwrapOr owner/mut flags");
    check(unwrapI->ownerName == "Option" && unwrapI->ownerId == optI->id,
          "Option<i32>.UnwrapOr concrete owner");
    checkEq(unwrapI->params.size(), 2, "Option<i32>.UnwrapOr receiver plus fallback");
    if (unwrapI->params.size() == 2) {
        const Param& receiver = unwrapI->params[0];
        check(receiver.name == "this" && receiver.mode == Mode::In,
              "Option<i32>.UnwrapOr hidden receiver");
        check(receiver.type.isPayloadEnum() && receiver.type.enumId == optI->id &&
                  receiver.type.typeArgs.size() == 1 && receiver.type.typeArgs[0] == Type::I32,
              "Option<i32>.UnwrapOr receiver concrete enum type");
        check(unwrapI->params[1].name == "fallback" && unwrapI->params[1].type == Type::I32,
              "Option<i32>.UnwrapOr fallback substituted i32");
    }
    check(unwrapI->returnType == Type::I32, "Option<i32>.UnwrapOr return substituted i32");
    check(unwrapS->returnType == Type::Str, "Option<str>.UnwrapOr return substituted str");
    check(unwrapS->params.size() == 2 && unwrapS->params[1].type == Type::Str,
          "Option<str>.UnwrapOr fallback substituted str");

    const Expr* unwrapIMatch = returnedMatchInFunction(unwrapI);
    const Expr* unwrapSMatch = returnedMatchInFunction(unwrapS);
    check(unwrapIMatch && unwrapIMatch->matchArms.size() == 2 &&
              unwrapIMatch->matchArms[1].patterns.size() == 1 &&
              unwrapIMatch->matchArms[1].patterns[0].bindings.size() == 1 &&
              unwrapIMatch->matchArms[1].patterns[0].bindings[0].type == Type::I32,
          "Option<i32>.UnwrapOr match binding substituted i32");
    check(unwrapSMatch && unwrapSMatch->matchArms.size() == 2 &&
              unwrapSMatch->matchArms[1].patterns.size() == 1 &&
              unwrapSMatch->matchArms[1].patterns[0].bindings.size() == 1 &&
              unwrapSMatch->matchArms[1].patterns[0].bindings[0].type == Type::Str,
          "Option<str>.UnwrapOr match binding substituted str");

    const Expr* tmplScoreMatch = returnedMatchInFunction(tmplScore);
    const Expr* scoreIMatch = returnedMatchInFunction(scoreI);
    check(tmplScoreMatch && tmplScoreMatch->matchArms.size() == 3 &&
              tmplScoreMatch->matchArms[0].guard,
          "Option.Score template retains guard");
    check(scoreIMatch && scoreIMatch->matchArms.size() == 3 &&
              scoreIMatch->matchArms[0].guard,
          "Option<i32>.Score clone keeps guard");
    if (tmplScoreMatch && scoreIMatch && tmplScoreMatch->matchArms[0].guard &&
        scoreIMatch->matchArms[0].guard) {
        const Expr* v = findGuardVar(*scoreIMatch->matchArms[0].guard, "v");
        check(v && v->type == Type::I32, "Option<i32>.Score guard binding substituted i32");
        check(scoreIMatch->matchArms[0].guard.get() !=
                  tmplScoreMatch->matchArms[0].guard.get(),
              "Option<i32>.Score guard clone does not alias template");
    }

    const Expr* resOrElseMatch = returnedMatchInFunction(resOrElse);
    check(resOrElseMatch && resOrElseMatch->matchArms.size() == 2,
          "Result<i32,str>.OrElse match expression cloned");
    if (resOrElseMatch && resOrElseMatch->matchArms.size() == 2) {
        const Pattern& okPattern = resOrElseMatch->matchArms[0].patterns[0];
        const Pattern& errPattern = resOrElseMatch->matchArms[1].patterns[0];
        check(okPattern.bindings.size() == 1 && okPattern.bindings[0].type == Type::I32,
              "Result<i32,str>.OrElse Ok binding i32");
        check(errPattern.bindings.size() == 1 && errPattern.bindings[0].type == Type::Str,
              "Result<i32,str>.OrElse Err binding str");
        check(okPattern.enumId == resIS->id && errPattern.enumId == resIS->id,
              "Result<i32,str>.OrElse patterns concrete enum id");
    }
    check(resOrElse->returnType == Type::I32 && resOrElse->params.size() == 2 &&
              resOrElse->params[1].type == Type::I32,
          "Result<i32,str>.OrElse signature substituted");

    const Expr* twiceCall = twiceI->body ? findCallBySymbolInStmt(*twiceI->body,
                                                                  functionIndex(unwrapI)) : nullptr;
    check(twiceCall && twiceCall->args.size() == 2 && twiceCall->args[0] &&
              twiceCall->args[0]->kind == Expr::Kind::Var &&
              twiceCall->args[0]->name == "this",
          "Twice clone calls same-instance UnwrapOr with hidden receiver this");
    check(factI->body && findCallBySymbolInStmt(*factI->body, functionIndex(factI)) != nullptr,
          "Fact clone recursive call reuses same clone");
    check(mutualA->body && findCallBySymbolInStmt(*mutualA->body, functionIndex(mutualB)) != nullptr,
          "MutualA clone calls MutualB clone");
    check(mutualB->body && findCallBySymbolInStmt(*mutualB->body, functionIndex(mutualA)) != nullptr,
          "MutualB clone calls MutualA clone");
    check(orElseI->body != nullptr && wrapBoxI->body != nullptr && resKeep->body != nullptr,
          "cloned generic enum method bodies retained");

    check(clearI->mutatesReceiver && clearI->isMethod && clearI->ownerIsEnum,
          "Option<i32>.Clear mut receiver flags");
    check(clearI->params.size() == 1 && clearI->params[0].mode == Mode::Ref,
          "Option<i32>.Clear hidden receiver Ref");
    const Expr* thisAssign = clearI->body ? findThisAssignmentInStmt(*clearI->body) : nullptr;
    check(thisAssign && thisAssign->b && thisAssign->b->kind == Expr::Kind::EnumConstruct &&
              thisAssign->b->enumId == optI->id && thisAssign->b->name == "None",
          "Option<i32>.Clear assigns concrete Option<i32>.None to this");

    check(unitIsA->params.size() == 1 && unitIsA->params[0].mode == Mode::In &&
              unitIsA->params[0].type.kind == Type::Kind::Enum &&
              unitIsA->params[0].type.enumId == unitI->id &&
              unitIsA->params[0].type.typeArgs.size() == 1 &&
              unitIsA->params[0].type.typeArgs[0] == Type::I32,
          "Unit<i32>.IsA scalar enum receiver concrete");
    check(unitFlip->mutatesReceiver && unitFlip->params.size() == 1 &&
              unitFlip->params[0].mode == Mode::Ref,
          "Unit<i32>.Flip mut Ref receiver");

    const StructDef* boxI = concreteStruct(program, "Box", {"i32"});
    const Function* boxGet = boxI ? methodClone(program, boxI->id, "Get") : nullptr;
    check(boxGet && boxGet->linkName() == "GEM.Box$g1$I$Get",
          "struct generic method clone present for collision comparison");
    if (boxGet) {
        check(unwrapI->linkName() != boxGet->linkName() &&
                  resOrElse->linkName() != boxGet->linkName(),
              "generic enum method links distinct from generic struct method links");
    }
    check(optBox != nullptr, "Option<Box<i32>> concrete instance present");

    for (Target target : {Target::LinuxX64, Target::WindowsX64}) {
        const std::string targetName = target == Target::LinuxX64 ? "linux" : "windows";
        Diagnostics codegenDiags;
        Codegen codegen(program, codegenDiags, target, false);
        const MachineModule module = codegen.generate();
        check(!codegenDiags.hasErrors(), "generic enum method codegen clean on " + targetName);
        std::set<std::string> symbols;
        for (const auto& symbol : module.symbols) symbols.insert(symbol.name);
        check(symbols.count("GEM.Main") == 1, targetName + " generic enum method Main emitted");
        check(symbols.count("GEM.Option$g1$I$UnwrapOr") == 1,
              targetName + " Option<i32>.UnwrapOr symbol emitted");
        check(symbols.count("GEM.Option$g1$S$UnwrapOr") == 1,
              targetName + " Option<str>.UnwrapOr symbol emitted");
        check(symbols.count("GEM.Option$g1$I$Score") == 1,
              targetName + " Option<i32>.Score symbol emitted");
        check(symbols.count("GEM.Result$g2$IS$OrElse") == 1,
              targetName + " Result<i32,str>.OrElse symbol emitted");
        check(symbols.count("GEM.Unit$g1$I$IsA") == 1,
              targetName + " Unit<i32>.IsA symbol emitted");
        check(symbols.count("GEM.Option$g1$L$UnwrapOr") == 0,
              targetName + " unreachable Option<i64>.UnwrapOr symbol absent");
        check(symbols.count("GEM.Dead") == 0, targetName + " dead function symbol absent");
        check(symbols.count("GEM.Option$g1$I$Unused") == 0,
              targetName + " unused generic enum method symbol absent");
        check(symbols.count("GEM.Option$g1$S$Score") == 0,
              targetName + " non-instantiated Score symbol absent");
    }

    expectClean("unused generic enum method body not checked", R"(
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
    expectClean("generic enum method per-instance valid selection", R"(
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
    expectCode("generic enum method invalid body per instantiation", R"(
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
    expectCode("generic enum method invalid guard per instantiation", R"(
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
    expectClean("generic enum method own type parameter", R"(
namespace B;
public enum Option<T> { None, Some(T), public U Id<U>(U x) => x; }
public i32 Main() { Option<i32> o = Option::<i32>.None; return o.Id(1); }
)");
    expectCode("growing generic enum method cycle", R"(
namespace B;
public struct Box<T> { public T V; }
public enum Option<T> {
    None, Some(T),
    public i32 Loop() {
        Option<Box<T>> b = Option::<Box<T>>.None;
        return b.Loop();
    }
}
public i32 Main() {
    Option<i32> o = Option::<i32>.None;
    return o.Loop();
}
)", "E0506");
    expectCode("cached generic enum method cycle", R"(
namespace B;
public enum Option<T> {
    None, Some(T),
    public i32 Recurse() {
        Option<i32> fixed = Option::<i32>.None;
        return fixed.Recurse();
    }
}
public i32 Main() {
    Option<i32> a = Option::<i32>.None;
    Option<i64> b = Option::<i64>.None;
    return a.Recurse() + b.Recurse();
}
)", "E0506");
    expectCode("generic enum method explicit type args", R"(
namespace B;
public enum Option<T> {
    None, Some(T),
    public T UnwrapOr(T fallback) => fallback;
}
public i32 Main() {
    Option<i32> o = Option::<i32>.None;
    return o.UnwrapOr::<i32>(0);
}
)", "E0502");
    expectCode("generic enum method type receiver", R"(
namespace B;
public enum Option<T> {
    None, Some(T),
    public T UnwrapOr(T fallback) => fallback;
}
public i32 Main() => Option::<i32>.UnwrapOr(0);
)", "E0406");
    expectCode("generic enum method field access", R"(
namespace B;
public enum Option<T> {
    None, Some(T),
    public T UnwrapOr(T fallback) => fallback;
}
public i32 Main() {
    Option<i32> o = Option::<i32>.None;
    return o.UnwrapOr;
}
)", "E0412");
    expectCode("generic enum mut method on immutable local", R"(
namespace B;
public enum Option<T> {
    None, Some(T),
    public mut void Clear() { this = Option::<T>.None; }
}
public i32 Main() {
    Option<i32> o = Option::<i32>.None;
    o.Clear();
    return 0;
}
)", "E0405");
    expectCode("generic enum readonly this assignment", R"(
namespace B;
public enum Option<T> {
    None, Some(T),
    public i32 Bad() { this = Option::<T>.None; return 0; }
}
public i32 Main() {
    Option<i32> o = Option::<i32>.None;
    return o.Bad();
}
)", "E0407");
    expectCode("generic enum method unknown enum path member stays E0412", R"(
namespace B;
public enum Option<T> { None, Some(T), public T UnwrapOr(T fallback) => fallback; }
public i32 Main() { Option<i32> o = Option::<i32>.Bogus; return 0; }
)", "E0412");

    expectFileClean("private generic enum method same namespace across files",
                    {"namespace Lib; public enum Option<T> { None, Some(T), "
                     "private T Hidden(T fallback) => fallback; "
                     "public T Expose(T fallback) => this.Hidden(fallback); }",
                     "namespace Lib; public i32 Peer(Option<i32> o) => o.Hidden(0);",
                     "namespace App; using Lib; public i32 Main() { "
                     "Option<i32> o = Option::<i32>.None; return o.Expose(1) + Peer(o); }"});
    expectFileCode("private generic enum method across namespaces",
                   {"namespace Lib; public enum Option<T> { None, Some(T), "
                    "private T Hidden(T fallback) => fallback; }",
                    "namespace App; using Lib; public i32 Main() { "
                    "Option<i32> o = Option::<i32>.None; return o.Hidden(0); }"},
                   "E0404");
}

} // namespace

void testConstGenerics() {
    expectClean("const generic functions and inference", R"(
namespace CG;
public const i32 K = 4;
public i32 Size<const N: i32>() => N * 2;
private i32 Sum<const N: i32>(in [i32; N] a) {
    mut i32 total = 0;
    for (mut i32 i = 0; i < N; i += 1) { total += a[i]; }
    return total;
}
public i32 Main() {
    [i32; 3] a = [1, 2, 3];
    return Size::<K>() + Size::<-2>() + Sum(a) + Sum::<3>(a);
}
)");
    expectClean("const generic structs, enums, and methods", R"(
namespace CG;
public struct Pair<T, const N: i32> {
    public T First;
    public [i32; N] Data;
    public i32 Size() => N;
    public i32 Own<const M: i32>(in [i32; M] b) => N * 10 + M + b[0];
}
public enum Maybe<T, const N: i32> {
    None,
    Some(T, [i32; N]),
    public i32 Size() => N;
}
public i32 Main() {
    [i32; 2] a = [1, 2];
    Pair<str, 2> p = Pair("x", a);
    Pair<str, 2> q = Pair::<str, 2>("x", a);
    Maybe<str, 2> m = Maybe.Some("y", a);
    return p.Size() + q.Own(a) + m.Size();
}
)");
    expectCode("const generic invalid kind", R"(
namespace CG;
public i32 F<const N: i64>() => 0;
public i32 Main() => F::<1>();
)", "E0900");
    expectCode("const generic invalid argument", R"(
namespace CG;
public const str S = "x";
public i32 F<const N: i32>() => N;
public i32 Main() => F::<S>();
)", "E0901");
    expectCode("const generic unbound inference", R"(
namespace CG;
public i32 F<const N: i32>() => N;
public i32 Main() => F();
)", "E0902");
    expectCode("const generic conflicting inference", R"(
namespace CG;
public i32 F<const N: i32>(in [i32; N] a, in [i32; N] b) => N;
public i32 Main() {
    [i32; 2] a = [1, 2];
    [i32; 3] b = [1, 2, 3];
    return F(a, b);
}
)", "E0903");
    expectCode("const generic bad array length", R"(
namespace CG;
private [i32; N] Make<const N: i32>() => [1; N];
public i32 Main() { [i32; 2] a = Make::<0>(); return a[0]; }
)", "E0700");
    expectCode("const generic recursion different value", R"(
namespace CG;
private i32 R<const N: i32>() {
    if (N == 4) { return R::<3>(); }
    return N;
}
public i32 Main() => R::<4>();
)", "E0506");

    expectClean("inline const generic expressions", R"(
namespace CG;
public const i32 Base = 4;
public i32 Add<const N: i32>() => N;
public struct Buf<const N: i32> { public i32 Len() => N; public i32 V; }
private i32 Next<const N: i32>() => Add::<N + 1>();
private i32 Make<const N: i32>(Buf<N + 1> b) => b.Len() + Next::<N>();
public i32 Main() {
    const i32 K = 3;
    Buf<1 + 2> b = Buf::<1 + 2>(0);
    return Add::<(2 + 3) * 4>() + Add::<Base * 2 + 1>() + Add::<K * 2>() +
           b.Len() + Make::<2>(Buf::<3>(0));
}
)");
    expectCode("inline const expression nonconstant", R"(
namespace CG;
public i32 F<const N: i32>() => N;
public i32 Main() { i32 x = 2; return F::<x + 1>(); }
)", "E0901");
    expectCode("inline const expression divide by zero", R"(
namespace CG;
public i32 F<const N: i32>() => N;
public i32 Main() => F::<1 / 0>();
)", "E0901");
    expectCode("inline const expression wrong type", R"(
namespace CG;
public const str S = "x";
public i32 F<const N: i32>() => N;
public i32 Main() => F::<S + 1>();
)", "E0901");
    expectCode("inline const expression uninferable pattern", R"(
namespace CG;
public struct Buf<const N: i32> { public [i32; N] Data; }
public i32 Peek<const N: i32>(Buf<N + 1> b) => N;
public i32 Main() {
    [i32; 4] a = [1, 2, 3, 4];
    Buf<4> b = Buf::<4>(a);
    return Peek(b);
}
)", "E0902");
    expectCode("inline const expression mismatch", R"(
namespace CG;
public struct Buf<const N: i32> { public [i32; N] Data; }
public i32 Take(Buf<1 + 2> b) => 0;
public i32 Main() {
    [i32; 4] a = [1, 2, 3, 4];
    Buf<4> b = Buf::<4>(a);
    return Take(b);
}
)", "E0310");

    expectClean("inline const generic extended operators", R"(
namespace CG;
public const i32 X = 5;
public const i32 N = 7;
public const u32 U = 4000000000;
public const f64 F = -3.9;
public i32 Add<const N: i32>() => N;
public struct Buf<const N: i32> {
    public [i32; N] Data;
    public i32 Len() => N;
    public i32 Sum<const M: i32>() => N + M;
}
public struct Wrap<T> { public T Value; }
public struct Holder { public Buf<((X > 2) ? N : 2)> Value; }
public struct Selector<const N: i32> {
    public Buf<((N > 2) ? N : 2)> Value;
    public i32 Len() => Value.Len();
}
public enum Vec<const N: i32> {
    Empty,
    Data([i32; N]),
    public i32 Len() => N;
}
private i32 Choose<const N: i32>() => Add::<((N > 2) ? N : 2)>();
private i32 TakePattern(Buf<((2 > 1) ? 3 : 4)> b) => b.Len();
private i32 TernPattern<const N: i32>(Buf<((N > 2) ? N : 2)> b) => N;
private i32 MixPattern<const N: i32>(in [i32; N] a, Buf<((2 > 1) ? 3 : 4)> b) =>
    N + b.Len();
public i32 Main() {
    [i32; 3] a = [1, 2, 3];
    [i32; 7] s = [1, 2, 3, 4, 5, 6, 7];
    [i32; 2] two = [1, 2];
    if (Add::<((X > 2) ? X + 1 : 0)>() != 6) { return 1; }
    if (Add::<((N >> 1) + 1)>() != 4) { return 2; }
    if (Add::<(X as i64 as i32)>() != 5) { return 3; }
    if (Add::<((F as i32))>() != -3) { return 4; }
    if (Add::<((U >> 1) as i32)>() != 2000000000) { return 5; }
    if (Add::<((1 < 2 && 3 >= 3 && 4 != 5) ? 12 : 0)>() != 12) { return 6; }
    if (Add::<((false && (1 / 0 == 1)) ? 0 : 1)>() != 1) { return 7; }
    if (Add::<(true ? false ? 8 : 9 : 10)>() != 9) { return 8; }
    if (Add::<(true ? 1 : false ? 2 : 3)>() != 1) { return 9; }
    if (Add::<(false ? 9 : true ? 8 : false ? 7 : 6)>() != 8) { return 10; }
    if (Add::<((!true) ? 0 : 1)>() != 1) { return 10; }
    Buf<((X > 2) ? N : 2)> b = Buf::<7>(s);
    if (b.Sum::<((X > 2) ? 1 : 2)>() != 8) { return 11; }
    Holder h = Holder(Buf::<7>(s));
    if (h.Value.Len() != 7) { return 12; }
    Selector<1> sel = Selector::<1>(Buf::<2>(two));
    if (sel.Len() != 2) { return 13; }
    Vec<((X > 2) ? 2 : 1)> ev = Vec::<((X > 2) ? 2 : 1)>.Empty;
    if (ev.Len() != 2) { return 14; }
    Wrap<Buf<((1 < 2) ? 3 : 4)>> w = Wrap::<Buf<3>>(Buf::<3>(a));
    if (w.Value.Len() != 3) { return 15; }
    if (TakePattern(Buf::<3>(a)) != 3) { return 16; }
    if (TernPattern::<1>(Buf::<2>(two)) != 1) { return 17; }
    if (MixPattern(a, Buf::<3>(a)) != 6) { return 18; }
    if (Choose::<3>() != 3) { return 19; }
    if (Choose::<1>() != 2) { return 20; }
    return 0;
}
)");
    expectCode("inline const extended comparison result", R"(
namespace CG;
public i32 F<const N: i32>() => N;
public i32 Main() => F::<(1 < 2)>();
)", "E0901");
    expectCode("inline const extended bool arithmetic", R"(
namespace CG;
public i32 F<const N: i32>() => N;
public i32 Main() => F::<((true + 1))>();
)", "E0901");
    expectCode("inline const extended float logical", R"(
namespace CG;
public i32 F<const N: i32>() => N;
public i32 Main() => F::<((1.5 && 2.0) ? 1 : 2)>();
)", "E0901");
    expectCode("inline const extended float shift", R"(
namespace CG;
public const f32 A = 1.5;
public const f32 B = 1.0;
public i32 F<const N: i32>() => N;
public i32 Main() => F::<((A << B) as i32)>();
)", "E0901");
    expectCode("inline const extended divide by zero", R"(
namespace CG;
public i32 F<const N: i32>() => N;
public i32 Main() => F::<((1 < 2) ? (1 / 0) : 2)>();
)", "E0901");
    expectCode("inline const extended overflow", R"(
namespace CG;
public i32 F<const N: i32>() => N;
public i32 Main() => F::<((true ? 2147483648 : 1))>();
)", "E0901");
    expectCode("inline const extended invalid cast target", R"(
namespace CG;
public i32 F<const N: i32>() => N;
public i32 Main() => F::<((1 as void))>();
)", "E0901");
    expectCode("inline const extended invalid cast source", R"(
namespace CG;
public i32 F<const N: i32>() => N;
public i32 Main() => F::<((true as i32))>();
)", "E0901");
    expectCode("inline const extended unparenthesized compare", R"(
namespace CG;
public i32 F<const N: i32>() => N;
public i32 Main() => F::<1 < 2>();
)", "E0901");
    expectCode("inline const extended unparenthesized right shift", R"(
namespace CG;
public i32 F<const N: i32>() => N;
public i32 Main() => F::<1 >> 1>();
)", "E0901");
    expectCode("inline const extended unparenthesized cast", R"(
namespace CG;
public i32 F<const N: i32>() => N;
public i32 Main() => F::<1 as i32>();
)", "E0901");
    expectCode("inline const extended unparenthesized ternary", R"(
namespace CG;
public i32 F<const N: i32>() => N;
public i32 Main() => F::<true ? 1 : 2>();
)", "E0901");
    expectCode("inline const extended uninferable pattern", R"(
namespace CG;
public struct Buf<const N: i32> { public [i32; N] Data; }
public i32 Peek<const N: i32>(Buf<((N > 2) ? N : 2)> b) => N;
public i32 Main() {
    [i32; 3] a = [1, 2, 3];
    Buf<3> b = Buf::<3>(a);
    return Peek(b);
}
)", "E0902");
    expectCode("inline const extended pattern mismatch", R"(
namespace CG;
public struct Buf<const N: i32> { public [i32; N] Data; }
public i32 Take(Buf<((2 > 1) ? 3 : 4)> b) => 0;
public i32 Main() {
    [i32; 4] a = [1, 2, 3, 4];
    Buf<4> b = Buf::<4>(a);
    return Take(b);
}
)", "E0310");
    expectCode("inline const extended constant pattern conflict", R"(
namespace CG;
public struct Pair<T, const K: i32> { public T First; public [i32; K] Data; }
private i32 Mix<T>(T x, Pair<T, ((2 > 1) ? 3 : 4)> p) => 0;
public i32 Main() {
    [i32; 4] a = [1, 2, 3, 4];
    Pair<str, 4> p = Pair::<str, 4>("x", a);
    return Mix("x", p);
}
)", "E0903");
    expectClean("const generic declaration-time locals ignore caller shadowing", R"(
namespace CG;
public const i32 K = 3;
public struct Buf<const N: i32> { public [i32; N] Data; public i32 Len() => N; }
public struct Holder<const M: i32> {
    public Buf<((K > 0) ? K : 1)> Value;
    public [i32; ((K > 0) ? K : 1)] Arr;
}
private i32 Get<const M: i32>(in [i32; M] a, Buf<((K > 0) ? K : 1)> b) => M;
public i32 Main() {
    const i32 K = 4;
    [i32; 3] a = [1, 2, 3];
    Holder<1> h = Holder::<1>(Buf::<3>(a), a);
    if (h.Value.Len() != 3) { return 1; }
    if (Get(a, Buf::<3>(a)) != 3) { return 2; }
    return 0;
}
)");
    expectClean("const generic pattern bindings and global constants", R"(
namespace CG;
public const i32 K = 3;
public struct Pair<T, const C: i32> { public T First; public [i32; C] Data; }
private i32 Mix<T>(T x, Pair<T, ((K > 0) ? K : 1)> p) => 0;
private i32 Bound<const N: i32>(in [i32; N] a, Pair<str, ((N > 0) ? N : 1)> p) => N;
private i32 Twice<const N: i32>(in [i32; N] a, in [i32; N * 2] b) => N;
public i32 Main() {
    const i32 K = 4;
    [i32; 3] a = [1, 2, 3];
    [i32; 6] six = [1, 2, 3, 4, 5, 6];
    if (Mix("x", Pair::<str, 3>("x", a)) != 0) { return 1; }
    if (Bound(a, Pair::<str, 3>("x", a)) != 3) { return 2; }
    if (Twice(a, six) != 3) { return 3; }
    return 0;
}
)");
    expectCode("const generic pattern ignores caller local shadowing", R"(
namespace CG;
public const i32 K = 3;
public struct Pair<T, const C: i32> { public T First; public [i32; C] Data; }
private i32 Mix<T>(T x, Pair<T, ((K > 0) ? K : 1)> p) => 0;
public i32 Main() {
    const i32 K = 4;
    [i32; 4] a = [1, 2, 3, 4];
    return Mix("x", Pair::<str, 4>("x", a));
}
)", "E0903");
    expectCode("const generic constant-only pattern invalid expression", R"(
namespace CG;
public struct Pair<T, const C: i32> { public T First; public [i32; C] Data; }
private i32 Bad<T>(T x, Pair<T, ((1 / 0))> p) => 0;
public i32 Main() {
    [i32; 3] a = [1, 2, 3];
    return Bad("x", Pair::<str, 3>("x", a));
}
)", "E0901");
    expectCode("const generic array pattern unbound expression", R"(
namespace CG;
private i32 Use<const N: i32>(in [i32; N * 2] a) => N;
public i32 Main() {
    [i32; 6] a = [1, 2, 3, 4, 5, 6];
    return Use(a);
}
)", "E0902");
    expectCode("inline const unparenthesized identifier comparison", R"(
namespace CG;
public i32 F<const N: i32>() => N;
public i32 Main() => F::<X < 2>();
)", "E0901");
    expectCode("inline const unparenthesized dotted comparison", R"(
namespace CG;
public const i32 K = 3;
public i32 F<const N: i32>() => N;
public i32 Main() => F::<Tests.K < 2>();
)", "E0901");
    expectCode("inline const unparenthesized unary greater-than", R"(
namespace CG;
public i32 F<const N: i32>() => N;
public i32 Main() => F::<1 > -2>();
)", "E0901");
    expectCode("inline const unparenthesized parenthesized greater-than", R"(
namespace CG;
public i32 F<const N: i32>() => N;
public i32 Main() => F::<1 > (2)>();
)", "E0901");
    expectCode("inline const unparenthesized local cast", R"(
namespace CG;
public struct Buf<const N: i32> { public [i32; N] Data; }
public i32 Main() { Buf<1 as i32> b = Buf::<1>([1]); return b.Data[0]; }
)", "E0901");
    expectClean("const generic separated and nested closing declarations", R"(
namespace CG;
public struct Buf<const N: i32> { public [i32; N] Data; public i32 Len() => N; }
public struct Wrap<T> { public T Value; }
public struct NestedHolder { public Wrap< Buf<3> > Value; }
public struct TripleHolder { public Wrap< Wrap< Buf<3> > > Value; }
public i32 Main() {
    [i32; 3] a = [1, 2, 3];
    Wrap< Buf<3> > w = Wrap::<Buf<3>>(Buf::<3>(a));
    Wrap< Wrap< Buf<3> > > w2 = Wrap::<Wrap<Buf<3>>>(Wrap::<Buf<3>>(Buf::<3>(a)));
    NestedHolder nh = NestedHolder(Wrap::<Buf<3>>(Buf::<3>(a)));
    TripleHolder th = TripleHolder(Wrap::<Wrap<Buf<3>>>(Wrap::<Buf<3>>(Buf::<3>(a))));
    mut i32 loops = 0;
    for (Wrap< Buf<3> > lw = Wrap::<Buf<3>>(Buf::<3>(a)); loops == 0; loops += 1) {
        if (lw.Value.Len() != 3) { return 1; }
    }
    return w.Value.Len() + w2.Value.Value.Len() + nh.Value.Value.Len() +
           th.Value.Value.Value.Len() + loops;
}
)");
    expectCode("inline const unparenthesized field comparison", R"(
namespace CG;
public struct Buf<const N: i32> { public [i32; N] Data; }
public struct S { public Buf<X < 2> b; }
public i32 Main() => 0;
)", "E0901");
    expectCode("inline const unparenthesized parameter comparison", R"(
namespace CG;
public struct Buf<const N: i32> { public [i32; N] Data; }
private i32 F(Buf<X < 2> b) => 0;
public i32 Main() => 0;
)", "E0901");
    expectCode("inline const unparenthesized return comparison", R"(
namespace CG;
public struct Buf<const N: i32> { public [i32; N] Data; }
private Buf<X < 2> F() => Buf::<1>([1]);
public i32 Main() => 0;
)", "E0901");
    expectCode("inline const unparenthesized local comparison no init", R"(
namespace CG;
public struct Buf<const N: i32> { public [i32; N] Data; }
public i32 Main() { Buf<X < 2> b; return 0; }
)", "E0901");
    expectCode("inline const unparenthesized field greater-than", R"(
namespace CG;
public struct Buf<const N: i32> { public [i32; N] Data; }
public struct S { public Buf<1 > 2> b; }
public i32 Main() => 0;
)", "E0901");
    expectCode("inline const unparenthesized parameter greater-than", R"(
namespace CG;
public struct Buf<const N: i32> { public [i32; N] Data; }
private i32 F(Buf<1 > 2> b) => 0;
public i32 Main() => 0;
)", "E0901");
    expectCode("inline const unparenthesized return greater-than", R"(
namespace CG;
public struct Buf<const N: i32> { public [i32; N] Data; }
private Buf<1 > 2> F() => Buf::<1>([1]);
public i32 Main() => 0;
)", "E0901");
    expectCode("inline const unparenthesized field right shift", R"(
namespace CG;
public struct Buf<const N: i32> { public [i32; N] Data; }
public struct S { public Buf<1 >> 2> b; }
public i32 Main() => 0;
)", "E0901");
    expectCode("inline const unparenthesized local identifier RHS", R"(
namespace CG;
public struct Buf<const N: i32> { public [i32; N] Data; }
public const i32 X = 2;
public i32 Main() { Buf<1 > X> b = Buf::<1>([1]); return 0; }
)", "E0901");
    expectCode("inline const unparenthesized local identifier arithmetic RHS", R"(
namespace CG;
public struct Buf<const N: i32> { public [i32; N] Data; }
public const i32 X = 2;
public i32 Main() { Buf<1 > X + 1> b = Buf::<1>([1]); return 0; }
)", "E0901");
    expectCode("inline const unparenthesized for identifier RHS", R"(
namespace CG;
public struct Buf<const N: i32> { public [i32; N] Data; }
public const i32 X = 2;
public i32 Main() {
    for (Buf<1 > X> b = Buf::<1>([1]); false; ) { }
    return 0;
}
)", "E0901");
    expectCode("inline const unparenthesized for identifier arithmetic RHS", R"(
namespace CG;
public struct Buf<const N: i32> { public [i32; N] Data; }
public const i32 X = 2;
public i32 Main() {
    for (Buf<1 > X + 1> b = Buf::<1>([1]); false; ) { }
    return 0;
}
)", "E0901");
    expectClean("comparison expression statements with calls indexing casts", R"(
namespace CG;
public struct V { public i32 X; }
public bool operator <(V a, V b) => a.X < b.X;
public bool operator <(V a, i32 b) => a.X < b;
public bool operator >(bool a, V b) => a ? b.X > 0 : false;
private V Make() => V(1);
public i32 Main() {
    V a = V(2);
    V b = V(3);
    V c = V(4);
    [i32; 1] arr = [1];
    a < Make() > c;
    a < arr[0] > c;
    a < 1 as i32 > c;
    a < (1 + 1) > c;
    a < 1 > b > c;
    return 0;
}
)");

    Program program;
    const Type four = Type::constInt(4);
    const Type five = Type::constInt(5);
    const Type neg = Type::constInt(-1);
    check(four != five && four == Type::constInt(4), "const integer type equality");
    check(typeName(four) == "4" && typeName(neg) == "-1", "const integer display name");
    check(encodeConcreteTypeMangle(four, program) == "K4:",
          "const generic argument mangle uses 32-bit value");
    check(encodeConcreteTypeMangle(neg, program) == "K4294967295:",
          "negative const argument mangle is collision-free");
    check(genericArgsKey({four}, program) != genericArgsKey({five}, program),
          "distinct const arguments produce distinct specialization keys");
    Type boxFour = Type::structType(-1, "Box");
    boxFour.hasExplicitTypeArgs = true;
    boxFour.typeArgs = {Type::I32, four};
    check(encodeConcreteTypeMangle(boxFour, program) == "T3:Box2:IK4:",
          "mixed type and const arguments encode both kinds");
    std::unordered_map<std::string, Type> bindings;
    bindings["N"] = four;
    Type array = Type::arrayType(Type::I32, 0);
    auto length = std::make_unique<Expr>();
    length->kind = Expr::Kind::Var;
    length->name = "N";
    array.arrayLengthExpr = std::shared_ptr<Expr>(length.release());
    array.arrayLengthHasConstParam = true;
    Type substituted = substituteTypeParams(array, bindings);
    check(typeContainsTypeParam(array) && !typeContainsTypeParam(
              substituteTypeParams(Type::arrayType(Type::I32, 4), bindings)),
          "const parameter arrays are pending while concrete arrays are not");
    check(substituted.arrayLengthExpr &&
              substituted.arrayLengthExpr->kind == Expr::Kind::IntLit &&
              substituted.arrayLengthExpr->intValue == 4,
          "substitution replaces const parameters in array length expressions");
    Expr sumExpr;
    sumExpr.kind = Expr::Kind::Binary;
    sumExpr.op = TokenKind::Plus;
    auto lhs = std::make_unique<Expr>();
    lhs->kind = Expr::Kind::Var;
    lhs->name = "N";
    auto rhs = std::make_unique<Expr>();
    rhs->kind = Expr::Kind::IntLit;
    rhs->intValue = 1;
    sumExpr.a = std::move(lhs);
    sumExpr.b = std::move(rhs);
    Type exprArg = Type::constExpr(std::make_shared<Expr>(std::move(sumExpr)), true);
    check(exprArg.isConstExpr() && typeContainsTypeParam(exprArg),
          "const expression argument tracks pending const parameter");
    Type substitutedExpr = substituteTypeParams(exprArg, bindings);
    check(substitutedExpr.isConstExpr() && substitutedExpr.constArgExpr &&
              substitutedExpr.constArgExpr->kind == Expr::Kind::Binary &&
              substitutedExpr.constArgExpr->a &&
              substitutedExpr.constArgExpr->a->kind == Expr::Kind::IntLit &&
              substitutedExpr.constArgExpr->a->intValue == 4,
          "substitution replaces const parameter inside expression argument");

    {
        Diagnostics astDiags;
        Lexer astLexer(R"(
namespace CG;
public i32 Add<const N: i32>() => N;
public i32 Pick<const N: i32>() {
    return Add::<((N > 2) ? N + 1 : 2)>();
}
public i32 Logic<const N: i32>() {
    return Add::<((N > 2 && !(N == 3)) ? N : 2)>();
}
public i32 Casted<const N: i32>() {
    return Add::<((N as i64 as i32))>();
}
public struct Box<T> { public T Value; }
public struct Wrap { public Box<((true ? 3 : 4))> Value; }
public struct Pat<const N: i32> { public Box<((N > 2) ? N : 2)> Value; }
public struct CastPat<const N: i32> { public Box<((N as i64 as i32))> Value; }
)", astDiags);
        Parser astParser(astLexer.lex(), astDiags);
        Program ast = astParser.parse();
        check(!astDiags.hasErrors(), "extended const expression AST source parses cleanly");
        const auto findFn = [&](const char* name) -> const Function* {
            for (const auto& fn : ast.functionTemplates) {
                if (fn && fn->name == name) return fn.get();
            }
            return nullptr;
        };
        const auto callTypeArg = [&](const Function* fn) -> const Type* {
            if (!fn || !fn->body || fn->body->stmts.empty() || !fn->body->stmts[0] ||
                !fn->body->stmts[0]->expr) {
                return nullptr;
            }
            const Expr* call = fn->body->stmts[0]->expr.get();
            if (call->kind != Expr::Kind::Call || !call->hasExplicitTypeArgs ||
                call->typeArgs.size() != 1) {
                return nullptr;
            }
            return &call->typeArgs[0];
        };
        const Type* pickArg = callTypeArg(findFn("Pick"));
        check(pickArg && pickArg->isConstExpr() && pickArg->constArgHasConstParam &&
                  pickArg->constArgExpr,
              "ternary const argument is a pending ConstExpr");
        if (pickArg && pickArg->constArgExpr) {
            const Expr& tern = *pickArg->constArgExpr;
            check(tern.kind == Expr::Kind::Ternary && tern.a && tern.b && tern.c &&
                      tern.a->kind == Expr::Kind::Binary && tern.a->op == TokenKind::Gt &&
                      tern.a->a && tern.a->a->kind == Expr::Kind::Var &&
                      tern.a->a->name == "N" && tern.b && tern.b->kind == Expr::Kind::Binary &&
                      tern.b->op == TokenKind::Plus && tern.c &&
                      tern.c->kind == Expr::Kind::IntLit && tern.c->intValue == 2,
                  "ternary const argument AST shape");
        }
        const Type* logicArg = callTypeArg(findFn("Logic"));
        check(logicArg && logicArg->isConstExpr() && logicArg->constArgExpr &&
                  logicArg->constArgExpr->kind == Expr::Kind::Ternary &&
                  logicArg->constArgExpr->a &&
                  logicArg->constArgExpr->a->kind == Expr::Kind::Binary &&
                  logicArg->constArgExpr->a->op == TokenKind::AmpAmp &&
                  logicArg->constArgExpr->a->b &&
                  logicArg->constArgExpr->a->b->kind == Expr::Kind::Unary &&
                  logicArg->constArgExpr->a->b->op == TokenKind::Bang &&
                  logicArg->constArgExpr->a->b->a &&
                  logicArg->constArgExpr->a->b->a->kind == Expr::Kind::Binary &&
                  logicArg->constArgExpr->a->b->a->op == TokenKind::EqEq,
              "logical and '!' const argument AST shape");
        const Type* castArg = callTypeArg(findFn("Casted"));
        check(castArg && castArg->isConstExpr() && castArg->constArgHasConstParam &&
                  castArg->constArgExpr &&
                  castArg->constArgExpr->kind == Expr::Kind::Cast &&
                  castArg->constArgExpr->castType == Type::I32 &&
                  castArg->constArgExpr->a &&
                  castArg->constArgExpr->a->kind == Expr::Kind::Cast &&
                  castArg->constArgExpr->a->castType == Type::I64 &&
                  castArg->constArgExpr->a->a &&
                  castArg->constArgExpr->a->a->kind == Expr::Kind::Var,
              "chained cast const argument AST shape");
        const StructDef* wrap = nullptr;
        const StructDef* pat = nullptr;
        for (const auto& def : ast.structs) {
            if (def && def->name == "Wrap") wrap = def.get();
        }
        for (const auto& def : ast.structTemplates) {
            if (def && def->name == "Pat") pat = def.get();
        }
        check(wrap && !wrap->fields.empty() && !wrap->fields[0].type.typeArgs.empty() &&
                  wrap->fields[0].type.typeArgs[0].isConstExpr() &&
                  wrap->fields[0].type.typeArgs[0].constArgExpr &&
                  wrap->fields[0].type.typeArgs[0].constArgExpr->kind == Expr::Kind::Ternary &&
                  wrap->fields[0].type.typeArgs[0].constArgExpr->a &&
                  wrap->fields[0].type.typeArgs[0].constArgExpr->a->kind == Expr::Kind::BoolLit &&
                  wrap->fields[0].type.typeArgs[0].constArgExpr->a->boolValue,
              "boolean literal const argument AST shape");
        check(pat && !pat->fields.empty() &&
                  pat->fields[0].type.typeArgs.size() == 1 &&
                  pat->fields[0].type.typeArgs[0].isConstExpr() &&
                  pat->fields[0].type.typeArgs[0].constArgHasConstParam,
              "generic field extended expression tracks pending const parameter");
        if (pat && !pat->fields.empty() &&
            pat->fields[0].type.typeArgs.size() == 1) {
            Type patSub = substituteTypeParams(pat->fields[0].type, {{"N", Type::constInt(5)}});
            const Type& subArg = patSub.typeArgs[0];
            check(subArg.isConstExpr() && subArg.constArgExpr &&
                      subArg.constArgExpr->kind == Expr::Kind::Ternary &&
                      subArg.constArgExpr->a &&
                      subArg.constArgExpr->a->kind == Expr::Kind::Binary &&
                      subArg.constArgExpr->a->a &&
                      subArg.constArgExpr->a->a->kind == Expr::Kind::IntLit &&
                      subArg.constArgExpr->a->a->intValue == 5 &&
                      subArg.constArgExpr->b &&
                      subArg.constArgExpr->b->kind == Expr::Kind::IntLit &&
                      subArg.constArgExpr->b->intValue == 5,
                  "substitution replaces const parameter inside ternary expression argument");
        }
        if (wrap && !wrap->fields.empty() && !wrap->fields[0].type.typeArgs.empty()) {
            Type wrapSub = substituteTypeParams(wrap->fields[0].type, {});
            const Type& subArg = wrapSub.typeArgs[0];
            check(subArg.isConstExpr() && subArg.constArgExpr &&
                      subArg.constArgExpr->kind == Expr::Kind::Ternary &&
                      subArg.constArgExpr->a &&
                      subArg.constArgExpr->a->kind == Expr::Kind::BoolLit &&
                      subArg.constArgExpr->a->boolValue,
                  "cloning preserves boolean literals in const expression arguments");
        }
    }
}

const DelegateDef* concreteDelegate(const Program& program, std::string_view name,
                                    std::initializer_list<std::string_view> args,
                                    std::string_view namespaceName = {}) {
    for (const auto& up : program.delegates) {
        if (!up || up->name != name || up->templateOrigin < 0 ||
            up->typeArgs.size() != args.size() ||
            (!namespaceName.empty() && up->namespaceName != namespaceName)) {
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

void testGenericDelegatePlaceholders() {
    const std::string source = R"(
namespace GenDel;
public delegate R Transform<T, R>(T value);
public struct Holder<T, R> {
    public Transform<T, R> Fn;
    public R Use(T value) => Fn(value);
}
public R ApplyTo<T, R>(Transform<T, R> f, T value) => f(value);
public i32 Main() {
    Transform<i32, str> f = (i32 x) => x > 0 ? "pos" : "neg";
    Holder<i32, str> h = Holder::<i32, str>(f);
    if (h.Use(1) != "pos") { return 1; }
    if (ApplyTo::<i32, str>(f, -1) != "neg") { return 2; }
    return 0;
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "generic delegate placeholder source should analyze cleanly");
    if (diags.hasErrors()) {
        for (const auto& d : diags.items()) {
            std::cerr << "  " << d.code << ": " << d.message << '\n';
        }
        return;
    }
    const DelegateDef* clone = concreteDelegate(program, "Transform", {"i32", "str"});
    check(clone != nullptr, "generic delegate concrete clone present");
    if (!clone) return;
    check(clone->templateOrigin >= 0 && clone->typeParams.empty() && clone->id >= 0,
          "generic delegate clone metadata");
    check(clone->returnType == Type::Str && clone->params.size() == 1 &&
              clone->params[0].type == Type::I32 && clone->params[0].mode == Mode::Value,
          "generic delegate clone signature concrete");
    const StructDef* holder = concreteStruct(program, "Holder", {"i32", "str"});
    check(holder != nullptr, "generic struct with generic delegate field present");
    if (!holder) return;
    check(holder->fields.size() == 1 && holder->fields[0].name == "Fn" &&
              holder->fields[0].offset == 0 && holder->size == 16 && holder->align == 8 &&
              holder->ownedFields.empty(),
          "generic struct delegate field layout");
    if (!holder->fields.empty()) {
        const Type& fieldType = holder->fields[0].type;
        check(fieldType.kind == Type::Kind::Delegate && fieldType.delegateId == clone->id &&
                  fieldType.typeArgs.size() == 2 && fieldType.typeArgs[0] == Type::I32 &&
                  fieldType.typeArgs[1] == Type::Str &&
                  typeName(fieldType) == "Transform<i32, str>",
              "generic struct field resolved to concrete delegate type");
    }
    const Type holderType = concreteType(*holder);
    check(abi::detail::valueSize(holderType, program) == 16,
          "generic struct delegate field size 16");
    const Function* use = methodClone(program, holder->id, "Use");
    check(use != nullptr && use->returnType == Type::Str && use->params.size() == 2 &&
              use->params[1].type == Type::I32,
          "generic struct method clone substitutes delegate field signature");
    const Function* applyTo = concreteFunction(program, "ApplyTo", {"i32", "str"});
    check(applyTo != nullptr && applyTo->returnType == Type::Str &&
              applyTo->params.size() == 2 &&
              applyTo->params[0].type.kind == Type::Kind::Delegate &&
              applyTo->params[0].type.delegateId == clone->id &&
              applyTo->params[0].type.typeArgs.size() == 2 &&
              applyTo->params[0].type.typeArgs[0] == Type::I32 &&
              applyTo->params[0].type.typeArgs[1] == Type::Str &&
              applyTo->params[1].type == Type::I32,
          "generic function clone resolves placeholder delegate parameter");
    check(concreteFunction(program, "ApplyTo", {"i32", "i32"}) == nullptr,
          "unused generic function delegate placeholder instance not cloned");
}

void testGenericDelegateMangling() {
    const std::string sourceA = R"(
namespace M;
public delegate R Transform<T, R>(T value);
public struct Box<T> { public T Value; }
public i32 Main() {
    Transform<str, i32> a = (str s) => 1;
    Transform<i32, str> b = (i32 x) => "x";
    Transform<Box<i32>, str> c = (Box<i32> box) => "nested";
    return 0;
}
)";
    const std::string sourceB = R"(
namespace M;
public delegate R Transform<T, R>(T value);
public struct Box<T> { public T Value; }
public i32 Main() {
    Transform<Box<i32>, str> c = (Box<i32> box) => "nested";
    Transform<i32, str> b = (i32 x) => "x";
    Transform<str, i32> a = (str s) => 1;
    return 0;
}
)";
    Diagnostics diagsA;
    Diagnostics diagsB;
    Program programA = analyze(sourceA, diagsA);
    Program programB = analyze(sourceB, diagsB);
    check(!diagsA.hasErrors() && !diagsB.hasErrors(),
          "generic delegate mangle sources analyze cleanly");
    if (diagsA.hasErrors() || diagsB.hasErrors()) return;
    const DelegateDef* strI32A = concreteDelegate(programA, "Transform", {"str", "i32"});
    const DelegateDef* i32StrA = concreteDelegate(programA, "Transform", {"i32", "str"});
    const DelegateDef* nestedA = concreteDelegate(programA, "Transform", {"Box<i32>", "str"});
    const DelegateDef* strI32B = concreteDelegate(programB, "Transform", {"str", "i32"});
    const DelegateDef* i32StrB = concreteDelegate(programB, "Transform", {"i32", "str"});
    const DelegateDef* nestedB = concreteDelegate(programB, "Transform", {"Box<i32>", "str"});
    check(strI32A && i32StrA && nestedA && strI32B && i32StrB && nestedB,
          "generic delegate mangle clones present");
    if (!(strI32A && i32StrA && nestedA && strI32B && i32StrB && nestedB)) return;
    auto typeFor = [](const DelegateDef& def) {
        Type type = Type::delegateType(def.id, def.name);
        type.typeArgs = def.typeArgs;
        type.hasExplicitTypeArgs = false;
        return type;
    };
    const std::string mA1 = encodeConcreteTypeMangle(typeFor(*strI32A), programA);
    const std::string mAL = encodeConcreteTypeMangle(typeFor(*i32StrA), programA);
    const std::string mAN = encodeConcreteTypeMangle(typeFor(*nestedA), programA);
    const std::string mB1 = encodeConcreteTypeMangle(typeFor(*strI32B), programB);
    const std::string mBL = encodeConcreteTypeMangle(typeFor(*i32StrB), programB);
    const std::string mBN = encodeConcreteTypeMangle(typeFor(*nestedB), programB);
    check(!mA1.empty() && mA1 == mB1 && mAL == mBL && mAN == mBN,
          "generic delegate mangle stable across instantiation order");
    check(mA1 != mAL && mAL != mAN && mA1 != mAN,
          "generic delegate mangle distinguishes argument tuples and nesting");
    Type placeholder = Type::delegateType(-1, "M.Transform");
    placeholder.typeArgs = {Type::Str, Type::I32};
    placeholder.hasExplicitTypeArgs = true;
    const std::string placeholderMangle = encodeConcreteTypeMangle(placeholder, programA);
    check(!placeholderMangle.empty() && placeholderMangle != mA1,
          "placeholder delegate mangle does not collide with concrete instance");

    const std::string alphaBeta = R"(
namespace Alpha;
public delegate R Transform<T, R>(T value);
)";
    const std::string betaBeta = R"(
namespace Beta;
public delegate R Transform<T, R>(T value);
)";
    const std::string app = R"(
namespace App;
public i32 Main() {
    Alpha.Transform<i32, str> a = (i32 x) => "a";
    Beta.Transform<i32, str> b = (i32 x) => "b";
    return 0;
}
)";
    Diagnostics multiDiags;
    Program multi = analyzeFiles({alphaBeta, betaBeta, app}, multiDiags);
    check(!multiDiags.hasErrors(), "cross-namespace generic delegate mangle source clean");
    if (!multiDiags.hasErrors()) {
        const DelegateDef* alpha = concreteDelegate(multi, "Transform", {"i32", "str"}, "Alpha");
        const DelegateDef* beta = concreteDelegate(multi, "Transform", {"i32", "str"}, "Beta");
        check(alpha && beta, "cross-namespace generic delegate clones present");
        if (alpha && beta) {
            const std::string alphaMangle =
                encodeConcreteTypeMangle(typeFor(*alpha), multi);
            const std::string betaMangle = encodeConcreteTypeMangle(typeFor(*beta), multi);
            check(alphaMangle != betaMangle,
                  "generic delegate mangle distinguishes template namespaces");
        }
    }

    if (const DelegateDef* tmpl = programA.delegateTemplates.empty()
                                      ? nullptr
                                      : programA.delegateTemplates[0].get()) {
        const std::unordered_map<std::string, Type> bindings{{"T", Type::Bool},
                                                             {"R", Type::I32}};
        auto clone = cloneDelegateTemplateForInstance(
            *tmpl, bindings, 0, {Type::Bool, Type::I32});
        check(clone != nullptr && clone->name == "Transform" &&
                  clone->namespaceName == "M" && clone->templateOrigin == 0 &&
                  clone->typeParams.empty() && clone->id == -1 &&
                  clone->typeArgs.size() == 2 && clone->typeArgs[0] == Type::Bool &&
                  clone->typeArgs[1] == Type::I32 && clone->returnType == Type::I32 &&
                  clone->params.size() == 1 && clone->params[0].name == "value" &&
                  clone->params[0].type == Type::Bool &&
                  clone->params[0].mode == Mode::Value,
              "cloneDelegateTemplateForInstance substitutes and resets metadata");
    } else {
        check(false, "generic delegate template available for clone helper check");
    }
}

void testGenericDelegateAbiAndLayout() {
    const std::string source = R"(
namespace DelAbi;
public delegate R Transform<T, R>(T value);
public struct Holder<T, R> {
    public Transform<T, R> Fn;
    public i32 N;
}
public struct Box<T> { public T Value; }
public i32 Main() {
    Transform<i32, str> a = (i32 x) => "x";
    Transform<str, i32> b = (str s) => 1;
    Holder<i32, str> h = Holder::<i32, str>(a, 1);
    Holder<str, i32> he = Holder::<str, i32>(b, 2);
    return h.N + he.N;
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "generic delegate ABI source analyzes cleanly");
    if (diags.hasErrors()) return;
    const StructDef* holder = concreteStruct(program, "Holder", {"i32", "str"});
    check(holder != nullptr, "generic delegate field struct present");
    if (!holder) return;
    check(holder->size == 24 && holder->align == 8 && holder->fields.size() == 2 &&
              holder->fields[0].offset == 0 && holder->fields[1].offset == 16,
          "generic delegate field struct layout");
    const Type holderType = concreteType(*holder);
    check(abi::detail::valueSize(holderType, program) == 24,
          "generic delegate field struct value size");
    check(abi::classifySysV(holderType, program).inMemory() &&
              !abi::classifyWindows(holderType, program).direct,
          "generic delegate field struct memory-class ABI");
    for (const auto& up : program.delegates) {
        if (!up || up->templateOrigin < 0) continue;
        Type type = Type::delegateType(up->id, up->name);
        type.typeArgs = up->typeArgs;
        check(abi::detail::valueSize(type, program) == 16,
              "generic delegate instance 16-byte value size");
        const auto sysv = abi::classifySysV(type, program);
        const auto win = abi::classifyWindows(type, program);
        check(sysv.inMemory() && sysv.size == 16 && !win.direct && win.byReference &&
                  win.sret && win.size == 16,
              "generic delegate instance memory-class ABI");
    }
}

int main() {
    testLexerAndParser();
    testSubstitutionLayoutAndMethods();
    testInferenceAndDiagnostics();
    testMangling();
    testAbiClassifier();
    testCodegenSymbols();
    testGenericEnumSubstitutionAndLayout();
    testGenericEnumDiagnostics();
    testGenericEnumCodegenSymbols();
    testGenericEnumReviewRegressions();
    testGenericEnumMethods();
    testMatchGuardClones();
    testConstGenerics();
    testGenericDelegatePlaceholders();
    testGenericDelegateMangling();
    testGenericDelegateAbiAndLayout();
    if (failures != 0) {
        std::cerr << failures << " generics unit check(s) failed\n";
    }
    return failures == 0 ? 0 : 1;
}
