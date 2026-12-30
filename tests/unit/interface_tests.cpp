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
#include <exception>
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
        for (auto& decl : part.constants) program.constants.push_back(std::move(decl));
        for (auto& def : part.delegates) program.delegates.push_back(std::move(def));
        for (auto& def : part.operators) program.operators.push_back(std::move(def));
        for (auto& def : part.interfaces) program.interfaces.push_back(std::move(def));
        for (auto& def : part.impls) program.impls.push_back(std::move(def));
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

bool hasMessageContaining(const Diagnostics& diags, std::string_view text) {
    for (const auto& d : diags.items()) {
        if (d.message.find(text) != std::string::npos) return true;
    }
    return false;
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

void expectNoCode(const std::string& label, const std::string& source, std::string_view code) {
    Diagnostics diags;
    analyze(source, diags);
    check(!hasCode(diags, code), label + " should not report " + std::string(code));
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
    if (!hasCode(diags, code)) {
        std::cerr << "  in " << label << ":\n";
        printErrors(diags);
    }
}

const StructDef* structNamed(const Program& program, std::string_view name) {
    for (const auto& up : program.structs) {
        if (up && up->name == name && up->templateOrigin < 0) return up.get();
    }
    return nullptr;
}

const EnumDef* enumNamed(const Program& program, std::string_view name) {
    for (const auto& up : program.enums) {
        if (up && up->name == name && up->templateOrigin < 0) return up.get();
    }
    return nullptr;
}

const InterfaceDef* interfaceNamed(const Program& program, std::string_view name) {
    for (const auto& up : program.interfaces) {
        if (up && up->name == name) return up.get();
    }
    return nullptr;
}

const StructDef* templateStruct(const Program& program, std::string_view name) {
    for (const auto& up : program.structTemplates) {
        if (up && up->name == name) return up.get();
    }
    return nullptr;
}

const EnumDef* templateEnum(const Program& program, std::string_view name) {
    for (const auto& up : program.enumTemplates) {
        if (up && up->name == name) return up.get();
    }
    return nullptr;
}

const Function* templateFunction(const Program& program, std::string_view name) {
    for (const auto& up : program.functionTemplates) {
        if (up && up->name == name) return up.get();
    }
    return nullptr;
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

const Function* findMethod(const Program& program, std::string_view owner,
                           std::string_view name) {
    for (const auto& fn : program.functions) {
        if (fn && fn->isMethod && !fn->isInterfaceMethod() && fn->ownerName == owner &&
            fn->name == name) {
            return fn.get();
        }
    }
    return nullptr;
}

const Function* findImplMethod(const Program& program, std::string_view interfaceName,
                               std::string_view owner, std::string_view method,
                               MethodKind kind = MethodKind::InterfaceImpl) {
    for (const auto& fn : program.functions) {
        if (fn && fn->isMethod && fn->methodKind == kind && fn->name == method &&
            fn->ownerName == owner &&
            (fn->resolvedInterfaceName == interfaceName || fn->interfaceName == interfaceName)) {
            return fn.get();
        }
    }
    return nullptr;
}

const Function* findClone(const Program& program, std::string_view name,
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

const Function* findOwnerMethodClone(const Program& program, std::string_view owner,
                                     std::string_view method,
                                     std::initializer_list<std::string_view> args) {
    for (const auto& up : program.functions) {
        if (!up || !up->isMethod || up->ownerName != owner || up->name != method ||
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

int functionIndex(const Program& program, const Function* target) {
    for (std::size_t i = 0; i < program.functions.size(); ++i) {
        if (program.functions[i].get() == target) return static_cast<int>(i);
    }
    return -1;
}

bool hasLinkName(const Program& program, std::string_view linkName) {
    for (const auto& up : program.functions) {
        if (up && up->linkName() == linkName) return true;
    }
    return false;
}

void collectCallsInExpr(const Expr& expr, std::vector<const Expr*>& out) {
    if (expr.kind == Expr::Kind::Call) out.push_back(&expr);
    if (expr.a) collectCallsInExpr(*expr.a, out);
    if (expr.b) collectCallsInExpr(*expr.b, out);
    if (expr.c) collectCallsInExpr(*expr.c, out);
    for (const auto& arg : expr.args) {
        if (arg) collectCallsInExpr(*arg, out);
    }
    for (const auto& arm : expr.matchArms) {
        if (arm.guard) collectCallsInExpr(*arm.guard, out);
        if (arm.body) collectCallsInExpr(*arm.body, out);
    }
}

void collectCallsInStmt(const Stmt& stmt, std::vector<const Expr*>& out) {
    if (stmt.expr) collectCallsInExpr(*stmt.expr, out);
    for (const auto& child : stmt.stmts) {
        if (child) collectCallsInStmt(*child, out);
    }
    if (stmt.thenBranch) collectCallsInStmt(*stmt.thenBranch, out);
    if (stmt.elseBranch) collectCallsInStmt(*stmt.elseBranch, out);
    for (const auto& arm : stmt.arms) {
        if (arm.guard) collectCallsInExpr(*arm.guard, out);
        if (arm.body) collectCallsInStmt(*arm.body, out);
    }
}

std::vector<const Expr*> callsInFunction(const Function* fn) {
    std::vector<const Expr*> out;
    if (fn && fn->body) collectCallsInStmt(*fn->body, out);
    return out;
}

std::vector<const Expr*> callsNamed(const Function* fn, std::string_view name) {
    std::vector<const Expr*> out;
    for (const Expr* call : callsInFunction(fn)) {
        if (call->name == name) out.push_back(call);
    }
    return out;
}

std::vector<int> callSymbolsNamed(const Function* fn, std::string_view name) {
    std::vector<int> symbols;
    for (const Expr* call : callsNamed(fn, name)) symbols.push_back(call->symbol);
    return symbols;
}

Type concreteStructType(const StructDef& def) {
    Type type = Type::structType(def.id, def.name);
    type.typeArgs = def.typeArgs;
    type.hasExplicitTypeArgs = false;
    return type;
}

Type concreteEnumType(const EnumDef& def) {
    Type type = def.hasPayload ? Type::payloadEnumType(def.id, def.name)
                               : Type::enumType(def.id, def.name);
    type.typeArgs = def.typeArgs;
    type.hasExplicitTypeArgs = false;
    return type;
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
        if (index < actual.chunks.size()) {
            check(actual.chunks[index] == expected, label + " chunk " + std::to_string(index));
        }
        ++index;
    }
    checkEq(actual.integerCount, integerCount, label + " integerCount");
    checkEq(actual.sseCount, sseCount, label + " sseCount");
}

void checkWindows(const abi::WindowsClassification& actual, const std::string& label,
                  std::uint32_t size, bool direct, bool byReference, bool sret) {
    checkEq(actual.size, size, label + " size");
    check(actual.direct == direct, label + " direct");
    check(actual.byReference == byReference, label + " byReference");
    check(actual.sret == sret, label + " sret");
}

void testParserMetadataAndBounds() {
    const std::string source = R"(
namespace Meta;
using std;

public interface Named {
    str Name();
    i32 Score();
    bool IsPositive() => this.Score() > 0;
}

public interface Ranked : Named {
    public i32 Rank();
    mut void Add(i32 d);
}

private interface Hidden {
    i32 Secret();
}

public struct Player {
    public str name;
    public i32 score;
}

impl Named for Player {
    str Name() => this.name;
    i32 Score() => this.score;
}

impl Ranked for Player {
    i32 Rank() => this.score / 10;
    mut void Add(i32 d) { this.score = this.score + d; }
}

public T Pick<T: Named + Ranked>(in T value) => value;
public struct Holder<U: Named> { public U value; public i32 Get() => this.value.Score(); }
public enum Wrap<V: Ranked> { Empty, Full(V) }
public i32 Main() {
    Player p = Player("a", 5);
    Player q = Pick(p);
    return q.Score();
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "interface metadata source analyzes cleanly");
    if (diags.hasErrors()) {
        printErrors(diags);
        return;
    }
    checkEq(program.interfaces.size(), 3, "interface count");
    const InterfaceDef* named = interfaceNamed(program, "Named");
    const InterfaceDef* ranked = interfaceNamed(program, "Ranked");
    const InterfaceDef* hidden = interfaceNamed(program, "Hidden");
    check(named && ranked && hidden, "all interfaces registered");
    if (!(named && ranked && hidden)) return;
    checkEq(static_cast<std::uint64_t>(named->id), 0, "Named id 0");
    checkEq(static_cast<std::uint64_t>(ranked->id), 1, "Ranked id 1");
    checkEq(static_cast<std::uint64_t>(hidden->id), 2, "Hidden id 2");
    check(named->resolvedName == "Meta.Named" && named->isPublic, "Named resolved metadata");
    check(!hidden->isPublic, "Hidden is private");
    checkEq(named->methods.size(), 3, "Named method count");
    if (named->methods.size() == 3) {
        const Function* nameMethod = named->methods[0].get();
        const Function* scoreMethod = named->methods[1].get();
        const Function* positiveMethod = named->methods[2].get();
        check(nameMethod->methodKind == MethodKind::InterfaceRequired,
              "Name is required interface method");
        check(scoreMethod->methodKind == MethodKind::InterfaceRequired,
              "Score is required interface method");
        check(positiveMethod->methodKind == MethodKind::InterfaceDefault && positiveMethod->body,
              "IsPositive is default interface method with body");
        check(!scoreMethod->mutatesReceiver && scoreMethod->params.size() == 1,
              "Score read-only hidden receiver");
        if (!scoreMethod->params.empty()) {
            check(scoreMethod->params[0].name == "this" &&
                      scoreMethod->params[0].mode == Mode::In &&
                      scoreMethod->params[0].type.isTypeParam() &&
                      scoreMethod->params[0].type.name == "Self",
                  "required interface method hidden this/Self");
        }
        check(positiveMethod->params[0].mode == Mode::In,
              "default interface method hidden this mode");
    }
    checkEq(ranked->supertraits.size(), 1, "Ranked supertrait count");
    if (ranked->supertraits.size() == 1) {
        const TypeBound& super = ranked->supertraits[0];
        check(super.rawName == "Named" && super.resolvedName == "Meta.Named",
              "supertrait raw/resolved names");
        checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(super.interfaceId)), 0,
                "supertrait interface id");
    }
    checkEq(ranked->methods.size(), 2, "Ranked method count");
    if (ranked->methods.size() == 2) {
        check(ranked->methods[0]->methodKind == MethodKind::InterfaceRequired,
              "Rank required");
        check(ranked->methods[1]->mutatesReceiver &&
                  ranked->methods[1]->methodKind == MethodKind::InterfaceRequired &&
                  ranked->methods[1]->params[0].mode == Mode::Ref,
              "mut interface method receiver Ref");
    }
    const StructDef* player = structNamed(program, "Player");
    check(player != nullptr, "Player struct present");
    checkEq(program.impls.size(), 2, "impl count");
    const ImplDef* namedImpl = nullptr;
    const ImplDef* rankedImpl = nullptr;
    for (const auto& impl : program.impls) {
        if (impl->resolvedInterfaceName == "Meta.Named") namedImpl = impl.get();
        if (impl->resolvedInterfaceName == "Meta.Ranked") rankedImpl = impl.get();
    }
    check(namedImpl && rankedImpl, "impls resolved interfaces");
    if (namedImpl && rankedImpl && player) {
        checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(namedImpl->interfaceId)), 0,
                "Named impl interface id");
        check(namedImpl->resolvedTargetName == "Meta.Player", "Named impl target name");
        check(namedImpl->resolvedTargetType.structId == player->id, "Named impl target id");
        check(rankedImpl->resolvedTargetType.structId == player->id, "Ranked impl target id");
    }
    const Function* implScore = findImplMethod(program, "Meta.Named", "Player", "Score");
    const Function* implName = findImplMethod(program, "Meta.Named", "Player", "Name");
    const Function* implAdd = findImplMethod(program, "Meta.Ranked", "Player", "Add");
    const Function* defaultPositive =
        findImplMethod(program, "Meta.Named", "Player", "IsPositive", MethodKind::SynthesizedDefault);
    check(implScore && implName && implAdd && defaultPositive,
          "impl and synthesized default functions registered");
    if (implScore && implAdd && defaultPositive && player) {
        check(implScore->isMethod && implScore->isInterfaceMethod() && !implScore->isExport,
              "impl method flags");
        check(implScore->methodKind == MethodKind::InterfaceImpl &&
                  implScore->resolvedInterfaceName == "Meta.Named" &&
                  implScore->interfaceName == "Named" && implScore->ownerName == "Player",
              "impl method ownership metadata");
        checkEq(implScore->params.size(), 1, "impl method hidden receiver only");
        if (!implScore->params.empty()) {
            check(implScore->params[0].mode == Mode::In &&
                      implScore->params[0].type.structId == player->id,
                  "impl receiver concrete Player In");
        }
        check(implAdd->mutatesReceiver && implAdd->params.size() == 2,
              "mut impl method receiver/params");
        if (implAdd->params.size() == 2) {
            check(implAdd->params[0].mode == Mode::Ref && implAdd->params[1].type == Type::I32,
                  "mut impl receiver Ref and scalar param");
        }
        const Type playerType = concreteStructType(*player);
        const std::string expectedScore =
            interfaceImplLinkName(playerType, "Meta.Named", "Score", program);
        const std::string expectedDefault =
            interfaceImplLinkName(playerType, "Meta.Named", "IsPositive", program);
        check(implScore->linkName() == expectedScore, "impl link name formula");
        check(defaultPositive->linkName() == expectedDefault, "default link name formula");
        check(defaultPositive->isMethod && !defaultPositive->isExport &&
                  defaultPositive->methodKind == MethodKind::SynthesizedDefault &&
                  defaultPositive->ownerName == "Player" &&
                  defaultPositive->namespaceName == "Meta",
              "synthesized default metadata");
        check(!implScore->linkName().empty() && implScore->linkName().find("$tr") != std::string::npos,
              "impl link name uses $tr segment");
    }
    const Function* pick = templateFunction(program, "Pick");
    const StructDef* holder = templateStruct(program, "Holder");
    const EnumDef* wrap = templateEnum(program, "Wrap");
    check(pick && holder && wrap, "bounded templates present");
    if (pick) {
        checkEq(pick->typeParams.size(), 1, "Pick type parameter count");
        if (pick->typeParams.size() == 1) {
            const TypeParam& param = pick->typeParams[0];
            check(param.name == "T", "Pick type parameter name");
            checkEq(param.bounds.size(), 2, "Pick bound count");
            if (param.bounds.size() == 2) {
                check(param.bounds[0].rawName == "Named" &&
                          param.bounds[0].resolvedName == "Meta.Named" &&
                          param.bounds[0].interfaceId == 0,
                      "Pick first bound resolved");
                check(param.bounds[1].rawName == "Ranked" &&
                          param.bounds[1].resolvedName == "Meta.Ranked" &&
                          param.bounds[1].interfaceId == 1,
                      "Pick second bound resolved");
            }
        }
    }
    if (holder && !holder->typeParams.empty() && !holder->typeParams[0].bounds.empty()) {
        check(holder->typeParams[0].name == "U" &&
                  holder->typeParams[0].bounds[0].resolvedName == "Meta.Named",
              "struct bound resolved");
    } else {
        check(false, "struct template bound metadata present");
    }
    if (wrap && !wrap->typeParams.empty() && !wrap->typeParams[0].bounds.empty()) {
        check(wrap->typeParams[0].name == "V" &&
                  wrap->typeParams[0].bounds[0].resolvedName == "Meta.Ranked",
              "enum bound resolved");
    } else {
        check(false, "enum template bound metadata present");
    }

    const std::string forSource = R"(
namespace ForTest;
public i32 For(i32 for) {
    mut i32 count = for + 1;
    return count;
}
public struct HasFor {
    public i32 for;
    public i32 Get() => this.for;
}
public interface Named { i32 Score(); }
public struct S { public i32 x; }
impl Named for S { i32 Score() => this.x; }
public i32 Main() {
    HasFor h = HasFor(3);
    return For(h.Get());
}
)";
    Diagnostics forDiags;
    Program forProgram = analyze(forSource, forDiags);
    check(!forDiags.hasErrors(), "identifier for and contextual for analyze cleanly");
    if (forDiags.hasErrors()) {
        printErrors(forDiags);
    } else {
        const StructDef* hasFor = structNamed(forProgram, "HasFor");
        const Function* forFn = findFree(forProgram, "For");
        check(hasFor && hasFor->fields.size() == 1 && hasFor->fields[0].name == "for",
              "struct field named for parsed");
        check(forFn && forFn->params.size() == 1 && forFn->params[0].name == "for",
              "parameter named for parsed");
        checkEq(forProgram.impls.size(), 1, "contextual for impl header parsed");
        if (!forProgram.impls.empty()) {
            check(forProgram.impls[0]->interfaceId == 0,
                  "contextual for impl resolved interface");
        }
    }

    const std::string recoverySource = R"(
namespace Recovery;
public interface I { i32 F(); }
public struct S { public i32 x; }
impl I S { i32 F() => 1; }
public i32 Main() => 0;
)";
    Diagnostics recoveryDiags;
    Program recovery = analyze(recoverySource, recoveryDiags);
    check(hasCode(recoveryDiags, "E0223"), "malformed impl header reports E0223");
    check(findFree(recovery, "Main") != nullptr, "recovery keeps following Main declaration");

    const std::string memberRecoverySource = R"(
namespace MemberRecovery;
public interface I {
    i32 field;
    i32 F();
}
public i32 Main() => 0;
)";
    Diagnostics memberDiags;
    Program memberProgram = analyze(memberRecoverySource, memberDiags);
    check(hasCode(memberDiags, "E0408"), "field-shaped interface member reports E0408");
    const InterfaceDef* recovered = interfaceNamed(memberProgram, "I");
    check(recovered && recovered->methods.size() == 1 && recovered->methods[0]->name == "F",
          "recovery keeps following interface method");
}

void testNamesMapsAndCollisions() {
    const std::string source = R"(
namespace Ids;
public interface I { i32 F(); }
public struct S { public i32 x; }
public enum E { A, B }
impl I for S { i32 F() => this.x; }
impl I for E { i32 F() => match (this) { E.A => 1, E.B => 2, }; }
public i32 Main() {
    S s = S(4);
    E e = E.B;
    return s.F() + e.F();
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "id-0 struct/enum/interface dispatch source analyzes cleanly");
    if (diags.hasErrors()) {
        printErrors(diags);
        return;
    }
    const StructDef* s = structNamed(program, "S");
    const EnumDef* e = enumNamed(program, "E");
    const InterfaceDef* iface = interfaceNamed(program, "I");
    check(s && e && iface, "id-0 declarations registered");
    if (!(s && e && iface)) return;
    checkEq(static_cast<std::uint64_t>(s->id), 0, "struct id 0");
    checkEq(static_cast<std::uint64_t>(e->id), 0, "enum id 0");
    checkEq(static_cast<std::uint64_t>(iface->id), 0, "interface id 0");
    const Function* structImpl = findImplMethod(program, "Ids.I", "S", "F");
    const Function* enumImpl = findImplMethod(program, "Ids.I", "E", "F");
    check(structImpl && enumImpl, "struct and enum impl methods coexist");
    if (!(structImpl && enumImpl)) return;
    check(structImpl != enumImpl, "struct/enum impl methods distinct functions");
    check(structImpl->linkName() != enumImpl->linkName(),
          "struct/enum id-0 impl link names differ");
    check(enumImpl->ownerIsEnum && !structImpl->ownerIsEnum,
          "impl ownerIsEnum distinguishes struct and enum id-0");
    const Function* mainFn = findFree(program, "Main");
    const std::vector<int> symbols = mainFn ? callSymbolsNamed(mainFn, "F") : std::vector<int>{};
    checkEq(symbols.size(), 2, "two interface F dot calls in Main");
    if (symbols.size() == 2) {
        checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(symbols[0])),
                static_cast<std::uint64_t>(static_cast<std::uint32_t>(functionIndex(program, structImpl))),
                "struct receiver dispatches to struct impl");
        checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(symbols[1])),
                static_cast<std::uint64_t>(static_cast<std::uint32_t>(functionIndex(program, enumImpl))),
                "enum receiver dispatches to enum impl");
    }

    expectFileClean("same-named interfaces across namespaces",
                    {"namespace Alpha; public interface I { i32 F(); } "
                     "public struct S { public i32 x; } "
                     "impl I for S { i32 F() => this.x; }",
                     "namespace Beta; public interface I { i32 G(); } "
                     "public struct S { public i32 y; } "
                     "impl I for S { i32 G() => this.y; } public i32 Main() => 0;"});
    Diagnostics namespaceDiags;
    Program namespaceProgram = analyzeFiles(
        {"namespace Alpha; public interface I { i32 F(); } "
         "public struct S { public i32 x; } "
         "impl I for S { i32 F() => this.x; }",
         "namespace Beta; public interface I { i32 G(); } "
         "public struct S { public i32 y; } "
         "impl I for S { i32 G() => this.y; } public i32 Main() => 0;"},
        namespaceDiags);
    check(!namespaceDiags.hasErrors(), "namespace interface source analyzes");
    if (!namespaceDiags.hasErrors()) {
        checkEq(namespaceProgram.interfaces.size(), 2, "two namespace interfaces");
        if (namespaceProgram.interfaces.size() == 2) {
            check(namespaceProgram.interfaces[0]->resolvedName == "Alpha.I" &&
                      namespaceProgram.interfaces[1]->resolvedName == "Beta.I",
                  "qualified interface names distinct");
            check(namespaceProgram.interfaces[0]->id != namespaceProgram.interfaces[1]->id,
                  "namespace interface ids distinct");
        }
        checkEq(namespaceProgram.impls.size(), 2, "two namespace impls");
        if (namespaceProgram.impls.size() == 2) {
            check(namespaceProgram.impls[0]->resolvedInterfaceName == "Alpha.I" &&
                      namespaceProgram.impls[1]->resolvedInterfaceName == "Beta.I",
                  "namespace impls resolve matching interfaces");
        }
    }

    expectCode("duplicate interface", "namespace Bad; public interface I { i32 F(); } "
                                     "public interface I { i32 G(); } public i32 Main() => 0;",
               "E0224");
    expectCode("interface struct collision", "namespace Bad; public struct I { public i32 x; } "
                                             "public interface I { i32 F(); } public i32 Main() => 0;",
               "E0224");
    expectCode("interface enum collision", "namespace Bad; public enum I { A, B } "
                                           "public interface I { i32 F(); } public i32 Main() => 0;",
               "E0224");
    expectCode("interface function collision",
               "namespace Bad; public i32 F() => 1; public interface F { i32 G(); } "
               "public i32 Main() => 0;",
               "E0224");
    expectCode("interface template collision",
               "namespace Bad; public struct Box<U> { public U v; } "
               "public interface Box { i32 F(); } public i32 Main() => 0;",
               "E0224");
    expectCode("interface builtin collision", "namespace std.Console; "
                                              "public interface Write { i32 F(); }",
               "E0224");

    expectFileCode("ambiguous interface bound across namespaces",
                   {"namespace Alpha; public interface I { i32 F(); }",
                    "namespace Beta; public interface I { i32 G(); }",
                    "namespace App; using Alpha; using Beta; "
                    "public i32 Use<T: I>(in T x) => x.F(); public i32 Main() => 0;"},
                   "E0225");
    expectFileClean("qualified ambiguous interface bound",
                    {"namespace Alpha; public interface I { i32 F(); }",
                     "namespace Beta; public interface I { i32 G(); }",
                     "namespace App; using Alpha; using Beta; "
                     "public i32 Use<T: Alpha.I>(in T x) => x.F(); public i32 Main() => 0;"});
}

void testSupertraitsAndBounds() {
    expectClean("supertrait chain declarations",
                "namespace Chain; public interface A { i32 A1(); } "
                "public interface B : A { i32 B1(); } "
                "public interface C : B { i32 C1(); } "
                "public struct S { public i32 x; } "
                "impl A for S { i32 A1() => this.x; } "
                "impl B for S { i32 B1() => this.x + 1; } "
                "impl C for S { i32 C1() => this.x + 2; } public i32 Main() => 0;");
    expectCode("duplicate supertrait",
               "namespace Bad; public interface A { i32 F(); } "
               "public interface B : A, A { i32 G(); } public i32 Main() => 0;",
               "E0226");
    expectCode("self supertrait cycle",
               "namespace Bad; public interface A : A { i32 F(); } public i32 Main() => 0;",
               "E0226");
    expectCode("mutual supertrait cycle",
               "namespace Bad; public interface A : B { i32 F(); } "
               "public interface B : A { i32 G(); } public i32 Main() => 0;",
               "E0226");
    expectCode("non-interface supertrait",
               "namespace Bad; public struct S { public i32 x; } "
               "public interface I : S { i32 F(); } public i32 Main() => 0;",
               "E0226");
    expectCode("non-interface bound",
               "namespace Bad; public struct S { public i32 x; } "
               "public i32 G<T: S>(in T x) => 0; public i32 Main() => 0;",
               "E0226");
    expectCode("duplicate bound",
               "namespace Bad; public interface A { i32 F(); } "
               "public i32 G<T: A + A>(in T x) => 0; public i32 Main() => 0;",
               "E0226");
    expectCode("unknown supertrait",
               "namespace Bad; public interface I : Missing { i32 F(); } public i32 Main() => 0;",
               "E0225");
    expectCode("unknown bound",
               "namespace Bad; public i32 G<T: Missing>(in T x) => 0; public i32 Main() => 0;",
               "E0225");
}

void testImplContractsDefaultsAndCoherence() {
    expectFileCode("orphan impl namespace",
                   {"namespace TraitNs; public interface Named { i32 Score(); }",
                    "namespace TypeNs; public struct C { public i32 z; }",
                    "namespace OrphanNs; using TraitNs; using TypeNs; "
                    "impl TraitNs.Named for TypeNs.C { i32 Score() => this.z; }"},
                   "E0227");
    expectFileClean("impl in trait and type namespaces",
                    {"namespace TraitNs; using TypeNs; public interface Named { i32 Score(); } "
                     "public interface Scored { i32 Score(); } "
                     "public struct A { public i32 x; } "
                     "impl Named for A { i32 Score() => this.x; }",
                     "namespace TypeNs; using TraitNs; public struct B { public i32 y; } "
                     "impl TraitNs.Scored for B { i32 Score() => this.y; } "
                     "public i32 Main() => 0;"});
    expectCode("builtin impl target", "namespace Bad; public interface I { i32 F(); } "
                                      "impl I for i32 { i32 F() => 0; } public i32 Main() => 0;",
               "E0227");
    expectCode("str impl target", "namespace Bad; public interface I { i32 F(); } "
                                  "impl I for str { i32 F() => 0; } public i32 Main() => 0;",
               "E0227");
    expectCode("buffer impl target", "namespace Bad; public interface I { i32 F(); } "
                                     "impl I for buffer { i32 F() => 0; } public i32 Main() => 0;",
               "E0227");
    expectCode("void impl target", "namespace Bad; public interface I { i32 F(); } "
                                   "impl I for void { i32 F() => 0; } public i32 Main() => 0;",
               "E0227");
    expectCode("interface impl target",
               "namespace Bad; public interface I { i32 F(); } "
               "public interface J { i32 G(); } impl I for J { i32 F() => 0; } "
               "public i32 Main() => 0;",
               "E0227");
    expectCode("duplicate exact impl",
               "namespace Bad; public interface I { i32 F(); } public struct S { public i32 x; } "
               "impl I for S { i32 F() => 1; } impl I for S { i32 F() => 2; } "
               "public i32 Main() => 0;",
               "E0228");
    expectCode("duplicate generic instance impl",
               "namespace Bad; public interface I { i32 F(); } public struct Box<U> { public U v; } "
               "impl I for Box<i32> { i32 F() => 1; } impl I for Box<i32> { i32 F() => 2; } "
               "public i32 Main() => 0;",
               "E0228");
    expectClean("distinct generic instance impls",
                "namespace Good; public interface I { i32 F(); } public struct Box<U> { public U v; } "
                "impl I for Box<i32> { i32 F() => this.v; } "
                "impl I for Box<i64> { i32 F() => this.v as i32; } public i32 Main() => 0;");
    expectCode("missing required method",
               "namespace Bad; public interface I { i32 F(); i32 G(); } "
               "public struct S { public i32 x; } impl I for S { i32 F() => 1; } "
               "public i32 Main() => 0;",
               "E0229");
    expectCode("extra impl method",
               "namespace Bad; public interface I { i32 F(); } public struct S { public i32 x; } "
               "impl I for S { i32 F() => 1; i32 G() => 2; } public i32 Main() => 0;",
               "E0229");
    expectCode("receiver mismatch",
               "namespace Bad; public interface I { mut i32 F(); } public struct S { public i32 x; } "
               "impl I for S { i32 F() => 1; } public i32 Main() => 0;",
               "E0229");
    expectCode("parameter count mismatch",
               "namespace Bad; public interface I { i32 F(i32 a); } public struct S { public i32 x; } "
               "impl I for S { i32 F(i32 a, i32 b) => a + b; } public i32 Main() => 0;",
               "E0229");
    expectCode("parameter type mismatch",
               "namespace Bad; public interface I { i32 F(i32 a); } public struct S { public i32 x; } "
               "impl I for S { i32 F(i64 a) => 0; } public i32 Main() => 0;",
               "E0229");
    expectCode("parameter mode mismatch",
               "namespace Bad; public interface I { i32 F(in S s); } public struct S { public i32 x; } "
               "impl I for S { i32 F(S s) => 0; } public i32 Main() => 0;",
               "E0229");
    expectCode("return type mismatch",
               "namespace Bad; public interface I { i32 F(); } public struct S { public i32 x; } "
               "impl I for S { i64 F() => 0; } public i32 Main() => 0;",
               "E0229");
    expectCode("missing supertrait impl",
               "namespace Bad; public interface Base { i32 B(); } "
               "public interface Sub : Base { i32 S(); } public struct S { public i32 x; } "
               "impl Sub for S { i32 S() => 1; } public i32 Main() => 0;",
               "E0229");
    expectCode("duplicate interface method",
               "namespace Bad; public interface I { i32 F(); i32 F(); } public i32 Main() => 0;",
               "E0402");
    expectCode("duplicate impl method",
               "namespace Bad; public interface I { i32 F(); } public struct S { public i32 x; } "
               "impl I for S { i32 F() => 1; i32 F() => 2; } public i32 Main() => 0;",
               "E0402");
    expectCode("interface invalid member modifier",
               "namespace Bad; public interface I { private i32 F(); } public i32 Main() => 0;",
               "E0408");
    expectCode("interface field member", "namespace Bad; public interface I { i32 field; } "
                                         "public i32 Main() => 0;",
               "E0408");
    expectCode("impl invalid member modifier",
               "namespace Bad; public interface I { i32 F(); } public struct S { public i32 x; } "
               "impl I for S { private i32 F() => 1; } public i32 Main() => 0;",
               "E0408");
    expectCode("impl field member",
               "namespace Bad; public interface I { i32 F(); } public struct S { public i32 x; } "
               "impl I for S { i32 F() => 1; i32 field; } public i32 Main() => 0;",
               "E0408");
    expectClean("interface generic method own type parameters",
                "namespace Ok; public interface I { i32 F<U>(U x); } public i32 Main() => 0;");
    expectClean("interface generic default own type parameters",
                "namespace Ok; public interface I { i32 F<U>(U x) => 0; } public i32 Main() => 0;");
    expectClean("impl generic method own type parameters",
                "namespace Ok; public interface I { i32 F<U>(U x); } public struct S { public i32 x; } "
                "impl I for S { i32 F<U>(U x) => 1; } public i32 Main() => 0;");
    expectClean("interface const own type parameters accepted",
                "namespace Ok; public interface I { i32 F<const N: i32>(); } public i32 Main() => 0;");
    expectClean("impl generic const own type parameters accepted",
                "namespace Ok; public interface I { i32 F<const N: i32>(in [i32; N] a); } "
                "public struct S { public i32 x; } "
                "impl I for S { i32 F<const M: i32>(in [i32; M] a) => M; } "
                "public i32 Main() => 0;");
    expectCode("impl generic method without interface generic params reports E0229",
               "namespace Bad; public interface I { i32 F(); } public struct S { public i32 x; } "
               "impl I for S { i32 F<U>(U x) => 1; } public i32 Main() => 0;",
               "E0229");
    expectFileCode("private interface cross-namespace",
                   {"namespace Priv; private interface Hidden { i32 Secret(); } "
                    "public struct S { public i32 x; } "
                    "impl Hidden for S { i32 Secret() => this.x; }",
                    "namespace App; using Priv; public i32 Main() { S s = S(1); return s.Secret(); }"},
                   "E0404");
    expectFileCode("private inherent blocks interface fallback",
                   {"namespace Block; public interface Named { i32 Score(); } "
                    "public struct S { public i32 x; private i32 Score() => this.x; } "
                    "impl Named for S { i32 Score() => this.x; }",
                    "namespace App; using Block; public i32 Main() { S s = S(1); return s.Score(); }"},
                   "E0404");

    const std::string contractSource = R"(
namespace Contracts;
public interface Base {
    i32 B();
    i32 Show() => this.B() * 10;
}
public interface Sub : Base {
    i32 S();
    i32 Total() => this.Show() + this.S();
}
public interface Calcs {
    i32 Base();
    i32 Fact(i32 n) => n <= 1 ? 1 : n * this.Fact(n - 1);
    i32 Default() => this.Base() + 1;
}
public struct P { public i32 x; }
impl Sub for P { i32 S() => this.x + 1; }
impl Base for P { i32 B() => this.x; }
public struct C { public i32 b; public i32 Base() => b + 100; }
impl Calcs for C {
    i32 Base() => this.b;
    i32 Default() => this.Base() + 5;
}
public i32 Main() {
    P p = P(2);
    C c = C(3);
    return p.Total() + c.Fact(3) + c.Default();
}
)";
    Diagnostics contractDiags;
    Program contract = analyze(contractSource, contractDiags);
    check(!contractDiags.hasErrors(), "contracts/defaults/forward supertrait analyze cleanly");
    if (contractDiags.hasErrors()) {
        printErrors(contractDiags);
    } else {
        const Function* baseB = findImplMethod(contract, "Contracts.Base", "P", "B");
        const Function* baseShow =
            findImplMethod(contract, "Contracts.Base", "P", "Show", MethodKind::SynthesizedDefault);
        const Function* subS = findImplMethod(contract, "Contracts.Sub", "P", "S");
        const Function* subTotal =
            findImplMethod(contract, "Contracts.Sub", "P", "Total", MethodKind::SynthesizedDefault);
        const Function* calcFact =
            findImplMethod(contract, "Contracts.Calcs", "C", "Fact", MethodKind::SynthesizedDefault);
        const Function* calcDefaultOverride =
            findImplMethod(contract, "Contracts.Calcs", "C", "Default", MethodKind::InterfaceImpl);
        const Function* calcDefaultSynthesized =
            findImplMethod(contract, "Contracts.Calcs", "C", "Default", MethodKind::SynthesizedDefault);
        check(baseB && baseShow && subS && subTotal && calcFact && calcDefaultOverride,
              "forward supertrait and default functions registered");
        check(calcDefaultSynthesized == nullptr, "overridden default is not synthesized");
        if (baseShow && baseB) {
            const std::vector<int> calls = callSymbolsNamed(baseShow, "B");
            checkEq(calls.size(), 1, "Base.Show calls this.B once");
            if (!calls.empty()) {
                checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(calls[0])),
                        static_cast<std::uint64_t>(static_cast<std::uint32_t>(functionIndex(contract, baseB))),
                        "Base.Show dispatches to concrete impl B");
            }
            check(baseShow->namespaceName == "Contracts" && !baseShow->isExport &&
                      baseShow->mutatesReceiver == false,
                  "synthesized default metadata");
        }
        if (subTotal && baseShow) {
            const std::vector<int> calls = callSymbolsNamed(subTotal, "Show");
            checkEq(calls.size(), 1, "Sub.Total calls Show once");
            if (!calls.empty()) {
                checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(calls[0])),
                        static_cast<std::uint64_t>(static_cast<std::uint32_t>(functionIndex(contract, baseShow))),
                        "Sub.Total dispatches to Base.Show implementation");
            }
        }
        if (calcFact) {
            const std::vector<int> calls = callSymbolsNamed(calcFact, "Fact");
            check(!calls.empty(), "recursive default calls itself");
            for (const int symbol : calls) {
                checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(symbol)),
                        static_cast<std::uint64_t>(static_cast<std::uint32_t>(functionIndex(contract, calcFact))),
                        "default recursion targets synthesized clone");
            }
        }
    }

    expectCode("default field access rejected",
               "namespace Bad; public interface I { i32 F() => this.x; } "
               "public struct S { public i32 x; } impl I for S {} public i32 Main() => 0;",
               "E0403");
    expectCode("default implicit field access rejected",
               "namespace Bad; public interface I { i32 F() => x; } "
               "public struct S { public i32 x; } impl I for S {} public i32 Main() => 0;",
               "E0403");
    expectCode("default inherent method rejected",
               "namespace Bad; public interface I { i32 F() => this.G(); } "
               "public struct S { public i32 x; public i32 G() => x; } impl I for S {} "
               "public i32 Main() => 0;",
               "E0403");
    expectCode("default enum payload match rejected",
               "namespace Bad; public interface I { i32 F() => match (this) { else => 1, }; } "
               "public enum E { A(i32), B } impl I for E {} public i32 Main() => 0;",
               "E0403");
    expectCode("default unknown self method rejected",
               "namespace Bad; public interface I { i32 F() => this.Missing(); } "
               "public struct S { public i32 x; } impl I for S {} public i32 Main() => 0;",
               "E0403");
    expectCode("default unrelated UFCS rejected",
               "namespace Bad; public interface A { i32 F() => B.G(this); } "
               "public interface B { i32 G(); } public struct S { public i32 x; } "
               "impl A for S {} impl B for S { i32 G() => 1; } public i32 Main() => 0;",
               "E0403");
    expectCode("default readonly this assignment rejected",
               "namespace Bad; public interface I { i32 F() => this = 1; } "
               "public struct S { public i32 x; } impl I for S {} public i32 Main() => 0;",
               "E0403");
    expectCode("impl readonly field assignment rejected",
               "namespace Bad; public interface I { i32 F(); } public struct S { public i32 x; } "
               "impl I for S { i32 F() { this.x = 2; return this.x; } } public i32 Main() => 0;",
               "E0407");

    expectFileClean("default body resolves interface namespace and usings",
                    {"namespace Helpers; public i32 Offset() => 5;",
                     "namespace IfaceNs; using Helpers; public interface I { i32 Base(); "
                     "i32 Boost() => this.Base() + Offset(); }",
                     "namespace TypeNs; using IfaceNs; public struct S { public i32 x; } "
                     "impl IfaceNs.I for S { i32 Base() => this.x; }",
                     "namespace App; using IfaceNs; using TypeNs; "
                     "public i32 Main() { S s = S(1); return s.Boost(); }"});
    Diagnostics defaultNsDiags;
    Program defaultNs = analyzeFiles(
        {"namespace Helpers; public i32 Offset() => 5;",
         "namespace IfaceNs; using Helpers; public interface I { i32 Base(); "
         "i32 Boost() => this.Base() + Offset(); }",
         "namespace TypeNs; using IfaceNs; public struct S { public i32 x; } "
         "impl IfaceNs.I for S { i32 Base() => this.x; }",
         "namespace App; using IfaceNs; using TypeNs; "
         "public i32 Main() { S s = S(1); return s.Boost(); }"},
        defaultNsDiags);
    if (!defaultNsDiags.hasErrors()) {
        const Function* boost =
            findImplMethod(defaultNs, "IfaceNs.I", "S", "Boost", MethodKind::SynthesizedDefault);
        const Function* helper = findFree(defaultNs, "Offset");
        check(boost && helper, "synthesized default and helper present");
        if (boost && helper) {
            check(boost->namespaceName == "IfaceNs", "synthesized default uses interface namespace");
            check(boost->usings.size() == 1 && boost->usings[0].path == "Helpers",
                  "synthesized default uses interface usings");
            const std::vector<int> calls = callSymbolsNamed(boost, "Offset");
            checkEq(calls.size(), 1, "default calls helper in interface using namespace");
            if (!calls.empty()) {
                checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(calls[0])),
                        static_cast<std::uint64_t>(static_cast<std::uint32_t>(functionIndex(defaultNs, helper))),
                        "default helper call resolves");
            }
        }
    } else {
        printErrors(defaultNsDiags);
    }

    const std::string privateDefaultInterface = R"(
namespace IfaceNs;
public interface I { i32 M(); i32 Call() => I.M(this); }
)";
    const std::string privateDefaultType = R"(
namespace TypeNs;
using IfaceNs;
private struct S { public i32 I; }
impl IfaceNs.I for S { i32 M() => this.I; }
public i32 Run() { S s = S(7); return s.Call(); }
)";
    const std::string privateDefaultCaller = R"(
namespace App;
using TypeNs;
public i32 Main() => Run();
)";
    expectFileClean("public default UFCS on private struct in another namespace with field I",
                    {privateDefaultInterface, privateDefaultType, privateDefaultCaller});
    Diagnostics privateDefaultDiags;
    Program privateDefault = analyzeFiles(
        {privateDefaultInterface, privateDefaultType, privateDefaultCaller}, privateDefaultDiags);
    if (!privateDefaultDiags.hasErrors()) {
        const Function* callDefault = findImplMethod(
            privateDefault, "IfaceNs.I", "S", "Call", MethodKind::SynthesizedDefault);
        const StructDef* target = structNamed(privateDefault, "S");
        const Function* run = findFree(privateDefault, "Run");
        check(callDefault && target && run, "cross-namespace private default clones present");
        if (callDefault && target) {
            check(callDefault->namespaceName == "IfaceNs",
                  "synthesized default uses public interface namespace");
            check(!target->isPublic && target->namespaceName == "TypeNs" &&
                      target->namespaceName != callDefault->namespaceName,
                  "default target type is private in another namespace");
        }
        if (run && callDefault) {
            const std::vector<int> calls = callSymbolsNamed(run, "Call");
            checkEq(calls.size(), 1, "Run calls default Call once");
            if (!calls.empty()) {
                checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(calls[0])),
                        static_cast<std::uint64_t>(
                            static_cast<std::uint32_t>(functionIndex(privateDefault, callDefault))),
                        "Run dispatches synthesized default in interface namespace");
            }
        }
    } else {
        printErrors(privateDefaultDiags);
    }

    expectClean("default match on interface method result",
                "namespace Good; public enum Color { Red, Green } "
                "public interface I { Color Get(); i32 Code() => match (this.Get()) { "
                "Color.Red => 1, Color.Green => 2, }; } "
                "public struct S { public i32 x; } "
                "impl I for S { Color Get() => Color.Red; } "
                "public i32 Main() { S s = S(0); return s.Code(); }");
    expectCode("default match on field rooted at this rejected",
               "namespace Bad; public enum Color { Red } "
               "public interface I { i32 F() => match (this.color) { Color.Red => 1, }; } "
               "public struct S { public Color color; } impl I for S {} public i32 Main() => 0;",
               "E0403");
}

void testConcreteResolutionAndReceivers() {
    const std::string source = R"(
namespace Res;
public interface Named { i32 Score(); }
public struct S {
    public i32 x;
    public i32 Score() => this.x + 100;
}
impl Named for S { i32 Score() => this.x; }
public i32 Main() {
    S s = S(1);
    i32 a = s.Score();
    i32 b = Named.Score(s);
    return a + b;
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "inherent-first resolution source analyzes cleanly");
    if (!diags.hasErrors()) {
        const Function* inherent = findMethod(program, "S", "Score");
        const Function* impl = findImplMethod(program, "Res.Named", "S", "Score");
        const Function* mainFn = findFree(program, "Main");
        check(inherent && impl && mainFn, "inherent and interface impl functions present");
        if (inherent && impl && mainFn) {
            const std::vector<int> calls = callSymbolsNamed(mainFn, "Score");
            checkEq(calls.size(), 2, "two Score calls in Main");
            if (calls.size() == 2) {
                checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(calls[0])),
                        static_cast<std::uint64_t>(static_cast<std::uint32_t>(functionIndex(program, inherent))),
                        "dot call prefers inherent method");
                checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(calls[1])),
                        static_cast<std::uint64_t>(static_cast<std::uint32_t>(functionIndex(program, impl))),
                        "UFCS selects interface impl");
            }
        }
    }

    const std::string ifaceLib = "namespace IfaceNs; public interface Named { i32 Score(); }";
    const std::string typeLib = "namespace TypeNs; using IfaceNs; public struct S { public i32 x; } "
                                "impl IfaceNs.Named for S { i32 Score() => this.x; }";
    expectFileCode("out-of-scope dot call",
                   {ifaceLib, typeLib,
                    "namespace App; using TypeNs; public i32 Main() { "
                    "S s = S(1); return s.Score(); }"},
                   "E0232");
    expectFileClean("qualified UFCS bypasses scope",
                    {ifaceLib, typeLib,
                     "namespace App; using TypeNs; public i32 Main() { "
                     "S s = S(1); return IfaceNs.Named.Score(s); }"});
    expectFileCode("private interface dot call",
                   {"namespace Lib; private interface Named { i32 Score(); } "
                    "public struct S { public i32 x; } "
                    "impl Named for S { i32 Score() => this.x; }",
                    "namespace App; using Lib; public i32 Main() { S s = S(1); return s.Score(); }"},
                   "E0404");
    expectFileCode("private inherent blocks fallback",
                   {"namespace Lib; public interface Named { i32 Score(); } "
                    "public struct S { public i32 x; private i32 Score() => x; } "
                    "impl Named for S { i32 Score() => x; }",
                    "namespace App; using Lib; public i32 Main() { S s = S(1); return s.Score(); }"},
                   "E0404");

    const std::string ambiguous = R"(
namespace Amb;
public interface A { i32 Score(); }
public interface B { i32 Score(); }
public struct S { public i32 x; }
impl A for S { i32 Score() => 1; }
impl B for S { i32 Score() => 2; }
public i32 Main() { S s = S(0); return s.Score() + A.Score(s) + B.Score(s); }
)";
    Diagnostics ambDiags;
    analyze(ambiguous, ambDiags);
    check(hasCode(ambDiags, "E0231"), "ambiguous concrete dot call reports E0231");
    expectClean("ambiguous concrete dot resolved by UFCS",
                "namespace Amb; public interface A { i32 Score(); } "
                "public interface B { i32 Score(); } public struct S { public i32 x; } "
                "impl A for S { i32 Score() => 1; } impl B for S { i32 Score() => 2; } "
                "public i32 Main() { S s = S(0); return A.Score(s) + B.Score(s); }");

    const std::string ufcs = R"(
namespace U;
public interface A { i32 Score(); }
public interface B { i32 Score(); }
public struct S { public i32 x; }
impl A for S { i32 Score() => this.x + 1; }
impl B for S { i32 Score() => this.x + 10; }
public i32 Main() { S s = S(3); return A.Score(s) + B.Score(s); }
)";
    Diagnostics ufcsDiags;
    Program ufcsProgram = analyze(ufcs, ufcsDiags);
    check(!ufcsDiags.hasErrors(), "UFCS disambiguation source analyzes cleanly");
    if (!ufcsDiags.hasErrors()) {
        const Function* implA = findImplMethod(ufcsProgram, "U.A", "S", "Score");
        const Function* implB = findImplMethod(ufcsProgram, "U.B", "S", "Score");
        const Function* mainFn = findFree(ufcsProgram, "Main");
        check(implA && implB && mainFn, "UFCS impl functions present");
        if (implA && implB && mainFn) {
            const std::vector<int> calls = callSymbolsNamed(mainFn, "Score");
            checkEq(calls.size(), 2, "two UFCS calls");
            if (calls.size() == 2) {
                checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(calls[0])),
                        static_cast<std::uint64_t>(static_cast<std::uint32_t>(functionIndex(ufcsProgram, implA))),
                        "A.Score resolves A impl");
                checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(calls[1])),
                        static_cast<std::uint64_t>(static_cast<std::uint32_t>(functionIndex(ufcsProgram, implB))),
                        "B.Score resolves B impl");
            }
        }
    }

    expectCode("UFCS without impl",
               "namespace Bad; public interface I { i32 Score(); } public struct S { public i32 x; } "
               "public struct Q { public i32 y; } impl I for S { i32 Score() => this.x; } "
               "public i32 Main() { Q q = Q(1); return I.Score(q); }",
               "E0233");
    expectCode("UFCS without receiver",
               "namespace Bad; public interface I { i32 F(); } public struct S { public i32 x; } "
               "impl I for S { i32 F() => this.x; } public i32 Main() { return I.F(); }",
               "E0233");
    expectCode("UFCS scalar receiver",
               "namespace Bad; public interface I { i32 F(); } public struct S { public i32 x; } "
               "impl I for S { i32 F() => this.x; } public i32 Main() { i32 q = 1; return I.F(q); }",
               "E0233");
    expectCode("unknown method on concrete receiver",
               "namespace Bad; public interface I { i32 F(); } public struct S { public i32 x; } "
               "impl I for S { i32 F() => this.x; } public i32 Main() { S s = S(1); return s.Missing(); }",
               "E0403");
    expectCode("mut interface method on immutable receiver",
               "namespace Bad; public interface I { mut void Set(i32 v); } "
               "public struct S { public i32 x; } impl I for S { mut void Set(i32 v) { this.x = v; } } "
               "public i32 Main() { S s = S(1); s.Set(2); return 0; }",
               "E0405");
    expectClean("rvalue read-only interface receiver",
                "namespace Good; public interface I { i32 Get(); } public struct S { public i32 x; } "
                "impl I for S { i32 Get() => this.x; } private S Make() => S(1); "
                "public i32 Main() => Make().Get();");
    expectClean("rvalue read-only interface-qualified receiver",
                "namespace Good; public interface I { i32 Get(); } public struct S { public i32 x; } "
                "impl I for S { i32 Get() => this.x; } private S Make() => S(1); "
                "public i32 Main() => I.Get(Make());");
    expectCode("mut interface-qualified rvalue receiver",
               "namespace Bad; public interface I { mut void Set(i32 v); } public struct S { public i32 x; } "
               "impl I for S { mut void Set(i32 v) { this.x = v; } } private S Make() => S(1); "
               "public i32 Main() { I.Set(Make(), 2); return 0; }",
               "E0406");
    expectCode("owned interface-qualified rvalue receiver",
               "namespace Bad; using std; public interface I { i32 Get(); } "
               "public struct O { public buffer Data; } impl I for O { i32 Get() => 1; } "
               "private O Make() => O(Buffer.New(4)); public i32 Main() => I.Get(Make());",
               "E0406");
    expectCode("mut rvalue interface receiver",
               "namespace Bad; public interface I { mut void Set(i32 v); } public struct S { public i32 x; } "
               "impl I for S { mut void Set(i32 v) { this.x = v; } } private S Make() => S(1); "
               "public i32 Main() { Make().Set(2); return 0; }",
               "E0406");
    expectCode("interface argument type mismatch",
               "namespace Bad; public interface I { i32 Add(i32 a); } public struct S { public i32 x; } "
               "impl I for S { i32 Add(i32 a) => this.x + a; } "
               "public i32 Main() { S s = S(1); return s.Add(\"x\"); }",
               "E0310");
    expectCode("interface argument count mismatch",
               "namespace Bad; public interface I { i32 Add(i32 a); } public struct S { public i32 x; } "
               "impl I for S { i32 Add(i32 a) => this.x + a; } "
               "public i32 Main() { S s = S(1); return s.Add(); }",
               "E0331");
    expectCode("interface argument mode mismatch",
               "namespace Bad; public interface I { i32 Mix(in S o); } public struct S { public i32 x; } "
               "impl I for S { i32 Mix(in S o) => this.x + o.x; } "
               "public i32 Main() { mut S p = S(1); mut S q = S(2); return p.Mix(ref q); }",
               "E0360");
    expectCode("interface borrow conflict",
               "namespace Bad; public interface I { mut void Mix(in S o); } "
               "public struct S { public i32 x; } "
               "impl I for S { mut void Mix(in S o) { this.x = this.x + o.x; } } "
               "public i32 Main() { mut S p = S(1); p.Mix(in p); return p.x; }",
               "E0363");
    expectCode("interface immutable ref argument",
               "namespace Bad; public interface I { void Set(ref S o); } public struct S { public i32 x; } "
               "impl I for S { void Set(ref S o) { o.x = 1; } } "
               "public i32 Main() { mut S p = S(1); S q = S(2); p.Set(ref q); return 0; }",
               "E0362");
    expectCode("interface borrow temporary",
               "namespace Bad; public interface I { void Set(ref S o); } public struct S { public i32 x; } "
               "impl I for S { void Set(ref S o) { o.x = 1; } } private S Make() => S(1); "
               "public i32 Main() { mut S p = S(1); p.Set(ref Make()); return 0; }",
               "E0361");
    expectCode("impl body mut call from readonly method rejected",
               "namespace Bad; public interface I { mut void Touch(in S o); i32 Bad(in S o); } "
               "public struct S { public i32 x; } "
               "impl I for S { mut void Touch(in S o) { this.x = this.x + o.x; } "
               "i32 Bad(in S o) { this.Touch(in o); return this.x; } } public i32 Main() => 0;",
               "E0405");
    expectCode("explicit UFCS receiver in conflicts with mut receiver",
               "namespace Bad; public interface I { mut i32 M(); } public struct S { public i32 x; } "
               "impl I for S { mut i32 M() => this.x; } "
               "public i32 Main() { mut S s = S(1); return I.M(in s); }",
               "E0360");
    expectCode("explicit UFCS receiver ref conflicts with readonly receiver",
               "namespace Bad; public interface I { i32 R(); } public struct S { public i32 x; } "
               "impl I for S { i32 R() => this.x; } "
               "public i32 Main() { mut S s = S(1); return I.R(ref s); }",
               "E0360");

    expectFileClean("interface path beats same-name namespace function", {
        "namespace PathT; public interface I { i32 F(); } public struct S { public i32 x; } "
        "impl I for S { i32 F() => this.x; }",
        "namespace PathT.I; using PathT; public i32 F(S s) => 99;",
        "namespace PathApp; using PathT; public i32 Main() { S s = S(3); return I.F(s); }",
    });
    Diagnostics pathDiags;
    Program pathProgram = analyzeFiles({
        "namespace PathT; public interface I { i32 F(); } public struct S { public i32 x; } "
        "impl I for S { i32 F() => this.x; }",
        "namespace PathT.I; using PathT; public i32 F(S s) => 99;",
        "namespace PathApp; using PathT; public i32 Main() { S s = S(3); return I.F(s); }",
    }, pathDiags);
    if (!pathDiags.hasErrors()) {
        const Function* impl = findImplMethod(pathProgram, "PathT.I", "S", "F");
        const Function* mainFn = findFree(pathProgram, "Main");
        const std::vector<int> calls = mainFn ? callSymbolsNamed(mainFn, "F") : std::vector<int>{};
        check(impl && calls.size() == 1, "interface path call present");
        if (impl && calls.size() == 1) {
            checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(calls[0])),
                    static_cast<std::uint64_t>(static_cast<std::uint32_t>(functionIndex(pathProgram, impl))),
                    "interface-qualified call beats same-name namespace function");
        }
    } else {
        printErrors(pathDiags);
    }
}

void testBoundedGenericsAndProvenance() {
    const std::string source = R"(
namespace Bound;
public interface Named { i32 Score(); }
public interface Ranked : Named { i32 Rank(); i32 Weighted() => this.Rank() * 10 + this.Score(); }
public interface Strong : Named { i32 Extra(); }
public interface Left { i32 Pick(); }
public interface Right { i32 Pick(); }
public interface Marker { }
public interface Other { i32 Score(); }
public struct Player { public i32 score; }
impl Named for Player { i32 Score() => this.score; }
impl Ranked for Player { i32 Rank() => this.score / 10; }
public struct StrongPlayer { public i32 score; }
impl Named for StrongPlayer { i32 Score() => this.score + 1; }
impl Strong for StrongPlayer { i32 Extra() => this.score * 2; }
public struct Tricky { public i32 x; public i32 Score() => this.x + 1000; }
impl Named for Tricky { i32 Score() => this.x + 1; }
impl Other for Tricky { i32 Score() => this.x + 50; }
public struct LeftPair { public i32 x; }
impl Left for LeftPair { i32 Pick() => this.x + 10; }
impl Right for LeftPair { i32 Pick() => this.x + 100; }
public struct Holder<T: Named> { public T Value; public i32 Read() => this.Value.Score(); }
public enum Wrapper<T: Named> { Empty, Full(T) }
public struct Marked { public i32 x; }
impl Marker for Marked {}
public i32 Describe<T: Named>(in T value) => value.Score();
public i32 WeightedScore<T: Ranked>(in T value) => value.Weighted();
public i32 StrongUse<T: Strong>(in T value) => value.Extra() + value.Score();
public i32 Strengthen<T: Named>(in T value) => StrongUse::<T>(value);
public i32 PickLeft<T: Left + Right>(in T value) => Left.Pick(value);
public i32 PickPair<A: Left, B: Right>(in A a, in B b) => a.Pick() * 100 + b.Pick();
public i32 AcceptMarker<T: Marker>(in T value) => 42;
public i32 ReadHolder<T: Named>(in Holder<T> holder) => holder.Value.Score();
public i32 ReadWrapper<T: Named>(in Wrapper<T> wrapper) => match (wrapper) {
    Wrapper.Empty => 0,
    Wrapper.Full(v) => v.Score(),
};
public i32 Main() {
    Player p = Player(43);
    Tricky t = Tricky(7);
    Holder<Tricky> h = Holder::<Tricky>(t);
    Wrapper<Tricky> w = Wrapper::<Tricky>.Full(t);
    StrongPlayer sp = StrongPlayer(5);
    LeftPair lp = LeftPair(3);
    Marked m = Marked(1);
    i32 read = h.Read();
    i32 trickyScore = Describe(t);
    return Describe::<Player>(p) + Describe(p) + WeightedScore(p) + StrongUse(sp) +
           Strengthen(sp) + PickLeft(lp) + PickPair(lp, lp) + AcceptMarker(m) +
           ReadHolder(in h) + ReadWrapper(in w) + read + trickyScore;
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "bounded generics/provenance source analyzes cleanly");
    if (diags.hasErrors()) {
        printErrors(diags);
    } else {
        const Function* describePlayer = findClone(program, "Describe", {"Player"});
        const Function* describeTricky = findClone(program, "Describe", {"Tricky"});
        const Function* weightedPlayer = findClone(program, "WeightedScore", {"Player"});
        const Function* strengthenSp = findClone(program, "Strengthen", {"StrongPlayer"});
        const Function* pickLeft = findClone(program, "PickLeft", {"LeftPair"});
        const Function* pickPair = findClone(program, "PickPair", {"LeftPair", "LeftPair"});
        const Function* readHolder = findClone(program, "ReadHolder", {"Tricky"});
        const Function* readWrapper = findClone(program, "ReadWrapper", {"Tricky"});
        const Function* holderRead = findOwnerMethodClone(program, "Holder", "Read", {"Tricky"});
        const Function* namedPlayer = findImplMethod(program, "Bound.Named", "Player", "Score");
        const Function* namedTricky = findImplMethod(program, "Bound.Named", "Tricky", "Score");
        const Function* otherTricky = findImplMethod(program, "Bound.Other", "Tricky", "Score");
        const Function* inherentTricky = findMethod(program, "Tricky", "Score");
        const Function* rankedWeighted =
            findImplMethod(program, "Bound.Ranked", "Player", "Weighted", MethodKind::SynthesizedDefault);
        const Function* leftImpl = findImplMethod(program, "Bound.Left", "LeftPair", "Pick");
        const Function* rightImpl = findImplMethod(program, "Bound.Right", "LeftPair", "Pick");
        check(describePlayer && describeTricky && weightedPlayer && strengthenSp && pickLeft &&
                  pickPair && readHolder && readWrapper && holderRead,
              "bounded generic clones present");
        check(namedPlayer && namedTricky && otherTricky && inherentTricky && rankedWeighted &&
                  leftImpl && rightImpl,
              "interface impl targets present");
        if (describePlayer && namedPlayer) {
            const std::vector<int> calls = callSymbolsNamed(describePlayer, "Score");
            checkEq(calls.size(), 1, "Describe<Player> has one Score call");
            if (!calls.empty()) {
                checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(calls[0])),
                        static_cast<std::uint64_t>(static_cast<std::uint32_t>(functionIndex(program, namedPlayer))),
                        "Describe<Player> dispatches Named impl");
            }
        }
        if (describeTricky && namedTricky) {
            const std::vector<int> calls = callSymbolsNamed(describeTricky, "Score");
            checkEq(calls.size(), 1, "Describe<Tricky> has one Score call");
            if (!calls.empty()) {
                checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(calls[0])),
                        static_cast<std::uint64_t>(static_cast<std::uint32_t>(functionIndex(program, namedTricky))),
                        "bound dispatch ignores concrete inherent/other impl");
            }
        }
        if (weightedPlayer && rankedWeighted) {
            const std::vector<int> calls = callSymbolsNamed(weightedPlayer, "Weighted");
            checkEq(calls.size(), 1, "WeightedScore<Player> has one Weighted call");
            if (!calls.empty()) {
                checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(calls[0])),
                        static_cast<std::uint64_t>(static_cast<std::uint32_t>(functionIndex(program, rankedWeighted))),
                        "Ranked default dispatch");
            }
        }
        if (strengthenSp) {
            const std::vector<int> calls = callSymbolsNamed(strengthenSp, "StrongUse");
            check(!calls.empty(), "Strengthen<StrongPlayer> calls StrongUse");
        }
        if (pickLeft && leftImpl) {
            const std::vector<int> calls = callSymbolsNamed(pickLeft, "Pick");
            checkEq(calls.size(), 1, "PickLeft has one Pick call");
            if (!calls.empty()) {
                checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(calls[0])),
                        static_cast<std::uint64_t>(static_cast<std::uint32_t>(functionIndex(program, leftImpl))),
                        "UFCS bound call targets Left impl");
            }
        }
        if (pickPair && leftImpl && rightImpl) {
            const std::vector<int> calls = callSymbolsNamed(pickPair, "Pick");
            checkEq(calls.size(), 2, "PickPair has two Pick calls");
            if (calls.size() == 2) {
                checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(calls[0])),
                        static_cast<std::uint64_t>(static_cast<std::uint32_t>(functionIndex(program, leftImpl))),
                        "first bounded parameter dispatches Left");
                checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(calls[1])),
                        static_cast<std::uint64_t>(static_cast<std::uint32_t>(functionIndex(program, rightImpl))),
                        "second bounded parameter dispatches Right");
            }
        }
        if (holderRead && namedTricky) {
            const std::vector<int> calls = callSymbolsNamed(holderRead, "Score");
            checkEq(calls.size(), 1, "Holder<Tricky>.Read has one Score call");
            if (!calls.empty()) {
                checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(calls[0])),
                        static_cast<std::uint64_t>(static_cast<std::uint32_t>(functionIndex(program, namedTricky))),
                        "generic struct field provenance dispatches Named");
            }
        }
        if (readHolder && namedTricky) {
            const std::vector<int> calls = callSymbolsNamed(readHolder, "Score");
            checkEq(calls.size(), 1, "ReadHolder<Tricky> has one Score call");
            if (!calls.empty()) {
                checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(calls[0])),
                        static_cast<std::uint64_t>(static_cast<std::uint32_t>(functionIndex(program, namedTricky))),
                        "generic struct parameter field provenance");
            }
        }
        if (readWrapper && namedTricky) {
            const std::vector<int> calls = callSymbolsNamed(readWrapper, "Score");
            checkEq(calls.size(), 1, "ReadWrapper<Tricky> has one Score call");
            if (!calls.empty()) {
                checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(calls[0])),
                        static_cast<std::uint64_t>(static_cast<std::uint32_t>(functionIndex(program, namedTricky))),
                        "enum binding provenance dispatches Named");
            }
        }
        if (callsNamed(describeTricky, "Score").size() == 1 && inherentTricky && otherTricky) {
            const int symbol = callSymbolsNamed(describeTricky, "Score")[0];
            check(symbol != functionIndex(program, inherentTricky) &&
                      symbol != functionIndex(program, otherTricky),
                  "bound dispatch does not select inherent or unrelated impl");
        }
    }

    expectCode("missing bound function instantiation",
               "namespace Bad; public interface I { i32 F(); } public struct S { public i32 x; } "
               "public i32 Use<T: I>(in T x) => x.F(); "
               "public i32 Main() { S s = S(1); return Use(s); }",
               "E0230");
    expectCode("missing bound struct instantiation",
               "namespace Bad; public interface I { i32 F(); } public struct S { public i32 x; } "
               "public struct Box<T: I> { public T v; public i32 Get() => this.v.F(); } "
               "public i32 Main() { Box<S> b = Box::<S>(S(1)); return b.Get(); }",
               "E0230");
    expectCode("missing bound enum instantiation",
               "namespace Bad; public interface I { i32 F(); } public struct S { public i32 x; } "
               "public enum Wrap<T: I> { Empty, Full(T) } "
               "public i32 Read<T: I>(in Wrap<T> w) => match (w) { Wrap.Empty => 0, Wrap.Full(v) => v.F(), }; "
               "public i32 Main() { Wrap<S> w = Wrap::<S>.Empty; return Read(in w); }",
               "E0230");
    expectCode("missing bound concrete impl target",
               "namespace Bad; public interface I { i32 F(); } public struct S { public i32 x; } "
               "public struct Box<T: I> { public T v; } public interface H { i32 Get(); } "
               "impl H for Box<S> { i32 Get() => this.v.F(); } public i32 Main() => 0;",
               "E0230");
    expectCode("per-instantiation bound failure",
               "namespace Bad; public interface I { i32 F(); } public struct Ok { public i32 x; } "
               "public struct BadS { public i32 y; } impl I for Ok { i32 F() => this.x; } "
               "public i32 Use<T: I>(in T x) => x.F(); "
               "public i32 Main() { Ok o = Ok(1); BadS b = BadS(2); return Use(o) + Use(b); }",
               "E0230");
    Diagnostics perInstantiationDiags;
    analyze("namespace Bad; public interface I { i32 F(); } public struct Ok { public i32 x; } "
            "public struct BadS { public i32 y; } impl I for Ok { i32 F() => this.x; } "
            "public i32 Use<T: I>(in T x) => x.F(); "
            "public i32 Main() { Ok o = Ok(1); BadS b = BadS(2); return Use(o) + Use(b); }",
            perInstantiationDiags);
    check(hasMessageContaining(perInstantiationDiags, "BadS") &&
              hasMessageContaining(perInstantiationDiags, "Use<BadS>"),
          "bound failure names the failing instantiation");
    expectCode("nested bound strengthening failure",
               "namespace Bad; public interface Named { i32 Score(); } "
               "public interface Strong : Named { i32 Extra(); } "
               "public struct Weak { public i32 x; } impl Named for Weak { i32 Score() => this.x; } "
               "public i32 StrongUse<T: Strong>(in T x) => x.Extra() + x.Score(); "
               "public i32 Strengthen<T: Named>(in T x) => StrongUse::<T>(x); "
               "public i32 Main() { Weak w = Weak(1); return Strengthen(w); }",
               "E0230");
    expectClean("pending forward bound obligation",
                "namespace Good; public interface Named { i32 Score(); } "
                "public i32 Use<T: Named>(in T x) => x.Score(); "
                "public struct S { public i32 x; } "
                "public i32 Main() { S s = S(1); return Use(s); } "
                "impl Named for S { i32 Score() => this.x; }");
    expectCode("method absent from declared bound reports E0403",
               "namespace Bad; public interface I { i32 F(); } public struct S { public i32 x; } "
               "impl I for S { i32 F() => this.x; } "
               "public i32 Use<T: I>(in T x) => x.Missing(); "
               "public i32 Main() { S s = S(1); return Use(s); }",
               "E0403");
    expectCode("ambiguous bound dot call",
               "namespace Bad; public interface A { i32 Score(); } "
               "public interface B { i32 Score(); } public struct S { public i32 x; } "
               "impl A for S { i32 Score() => 1; } impl B for S { i32 Score() => 2; } "
               "public i32 Use<T: A + B>(in T x) => x.Score(); "
               "public i32 Main() { S s = S(0); return Use(s); }",
               "E0231");
    expectClean("bound UFCS resolves ambiguity",
                "namespace Good; public interface A { i32 Score(); } "
                "public interface B { i32 Score(); } public struct S { public i32 x; } "
                "impl A for S { i32 Score() => 1; } impl B for S { i32 Score() => 2; } "
                "public i32 UseLeft<T: A + B>(in T x) => A.Score(x); "
                "public i32 UseRight<T: A + B>(in T x) => B.Score(x); "
                "public i32 Main() { S s = S(0); return UseLeft(s) + UseRight(s); }");
    expectClean("empty marker interface bound",
                "namespace Good; public interface Marker { } public struct S { public i32 x; } "
                "impl Marker for S {} public i32 Accept<T: Marker>(in T x) => 1; "
                "public i32 Main() { S s = S(1); return Accept(s) - 1; }");
    expectCode("generic interface declaration rejected",
               "namespace Bad; public interface Mapper<T> { T Map(T x); } public i32 Main() => 0;",
               "E0234");
    expectCode("generic impl header rejected",
               "namespace Bad; public interface I { i32 F(); } public struct S { public i32 x; } "
               "impl<U> I for S { i32 F() => 0; } public i32 Main() => 0;",
               "E0234");
    expectCode("impl interface type args rejected",
               "namespace Bad; public interface I { i32 F(); } public struct S { public i32 x; } "
               "impl I<i32> for S { i32 F() => 1; } public i32 Main() => 0;",
               "E0234");
    expectCode("default method type args rejected",
               "namespace Bad; public interface I { i32 F(); i32 M() => this.F::<i32>(); } "
               "public struct S { public i32 x; } impl I for S { i32 F() => this.x; } "
               "public i32 Main() { S s = S(1); return s.M(); }",
               "E0502");
    expectCode("UFCS receiver type args rejected",
               "namespace Bad; public interface I { i32 F(); } public struct S { public i32 x; } "
               "impl I for S { i32 F() => this.x; } "
               "public i32 Main() { S s = S(1); return I::<i32>.F(s); }",
               "E0502");
    expectCode("interface duplicate parameter without impl",
               "namespace Bad; public interface I { i32 F(i32 a, i32 a); } public i32 Main() => 0;",
               "E0304");
    expectCode("interface void parameter without impl",
               "namespace Bad; public interface I { i32 F(void a); } public i32 Main() => 0;",
               "E0305");

    const std::string nestedSource = R"(
namespace Nested;
public interface Named { i32 Score(); }
public struct Leaf { public i32 v; }
public struct Outer { public Leaf leaf; }
public struct Box<T> { public T Value; }
impl Named for Leaf { i32 Score() => this.v; }
impl Named for Outer { i32 Score() => this.leaf.v + 20; }
impl Named for Box<Outer> { i32 Score() => this.Value.Score() + 200; }
public i32 UseNested(in Box<Outer> box) => box.Score();
public i32 Main() {
    Leaf leaf = Leaf(2);
    Outer outer = Outer(leaf);
    Box<Outer> box = Box::<Outer>(outer);
    return UseNested(in box);
}
)";
    Diagnostics nestedDiags;
    try {
        Program nested = analyze(nestedSource, nestedDiags);
        check(!nestedDiags.hasErrors(), "nested Box<Outer> impl with Outer containing Leaf analyzes cleanly");
        if (nestedDiags.hasErrors()) {
            printErrors(nestedDiags);
        } else {
            const Function* impl = findImplMethod(nested, "Nested.Named", "Box", "Score");
            check(impl != nullptr, "concrete generic Box<Outer> impl registered");
            for (Target target : {Target::LinuxX64, Target::WindowsX64}) {
                const std::string targetName = target == Target::LinuxX64 ? "linux" : "windows";
                const std::set<std::string> symbols =
                    codegenSymbols(nested, target, false, targetName + " nested Box<Outer>");
                check(!symbols.empty(), targetName + " nested Box<Outer> codegen symbols nonempty");
            }
        }
    } catch (const std::exception& ex) {
        check(false, std::string("nested Box<Outer> impl threw: ") + ex.what());
    }

    const std::string composedSource = R"(
namespace Composed;
public interface Base { i32 BaseM(); }
public interface Sub : Base { i32 SubM(); }
public interface Named { i32 Score(); }
public struct Player { public i32 score; public i32 Score() => 1000; }
impl Named for Player { i32 Score() => 5; }
public struct Box<T> { public T V; public T Get() => this.V; }
public i32 Read<T: Named>(in T t) {
    Box<T> b = Box::<T>(t);
    T got = b.Get();
    return b.V.Score() + got.Score();
}
public i32 Concrete(in Box<Player> b) => b.V.Score();
public enum Wrap<T> { Empty, Full(T) }
public i32 ReadWrap<T: Named>(in Wrap<T> w) => match (w) {
    Wrap.Empty => 0,
    Wrap.Full(v) => v.Score(),
};
public i32 ConcreteWrap(in Wrap<Player> w) => match (w) {
    Wrap.Empty => 0,
    Wrap.Full(v) => v.Score(),
};
public i32 ReadNested<T: Named>(in Wrap<Box<T>> w) => match (w) {
    Wrap.Empty => 0,
    Wrap.Full(v) => v.V.Score(),
};
public struct Inner<U: Base> { public U V; }
public struct Outer<T: Sub> { public Inner<T> I; public i32 Run() => this.I.V.SubM(); }
public i32 UseOuter<T: Sub>(in Outer<T> o) => o.I.V.SubM();
public struct P { public i32 x; }
impl Base for P { i32 BaseM() => this.x; }
impl Sub for P { i32 SubM() => this.x + 1; }
public i32 Main() {
    Player p = Player(3);
    Box<Player> b = Box::<Player>(p);
    Wrap<Player> w = Wrap::<Player>.Full(p);
    Wrap<Box<Player>> wb = Wrap::<Box<Player>>.Empty;
    P q = P(4);
    Inner<P> i = Inner::<P>(q);
    Outer<P> o = Outer::<P>(i);
    return Read::<Player>(p) + Concrete(in b) + ReadWrap::<Player>(in w) +
           ConcreteWrap(in w) + ReadNested::<Player>(in wb) + o.Run() +
           UseOuter::<P>(in o);
}
)";
    Diagnostics composedDiags;
    Program composed = analyze(composedSource, composedDiags);
    check(!composedDiags.hasErrors(), "nested generic provenance composition source analyzes cleanly");
    if (composedDiags.hasErrors()) {
        printErrors(composedDiags);
    } else {
        const Function* read = findClone(composed, "Read", {"Player"});
        const Function* concrete = findFree(composed, "Concrete");
        const Function* readWrap = findClone(composed, "ReadWrap", {"Player"});
        const Function* concreteWrap = findFree(composed, "ConcreteWrap");
        const Function* readNested = findClone(composed, "ReadNested", {"Player"});
        const Function* namedImpl =
            findImplMethod(composed, "Composed.Named", "Player", "Score");
        const Function* inherent = findMethod(composed, "Player", "Score");
        const Function* boxGet = findOwnerMethodClone(composed, "Box", "Get", {"Player"});
        const Function* subImpl = findImplMethod(composed, "Composed.Sub", "P", "SubM");
        const Function* outerRun = findOwnerMethodClone(composed, "Outer", "Run", {"P"});
        const Function* useOuter = findClone(composed, "UseOuter", {"P"});
        check(read && concrete && readWrap && concreteWrap && readNested && namedImpl &&
                  inherent && boxGet && subImpl && outerRun && useOuter,
              "nested provenance composition clones present");
        if (read && namedImpl) {
            const std::vector<int> calls = callSymbolsNamed(read, "Score");
            checkEq(calls.size(), 2, "Read<Player> has two Score calls");
            for (const int symbol : calls) {
                checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(symbol)),
                        static_cast<std::uint64_t>(
                            static_cast<std::uint32_t>(functionIndex(composed, namedImpl))),
                        "unbounded Box field carries Named provenance");
            }
        }
        if (read && boxGet) {
            const std::vector<int> calls = callSymbolsNamed(read, "Get");
            checkEq(calls.size(), 1, "Read<Player> calls Box.Get once");
            if (!calls.empty()) {
                checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(calls[0])),
                        static_cast<std::uint64_t>(
                            static_cast<std::uint32_t>(functionIndex(composed, boxGet))),
                        "compound Box provenance still resolves concrete method");
            }
        }
        if (concrete && inherent && namedImpl) {
            const std::vector<int> calls = callSymbolsNamed(concrete, "Score");
            checkEq(calls.size(), 1, "Concrete Box<Player> has one Score call");
            if (!calls.empty()) {
                const int symbol = calls[0];
                checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(symbol)),
                        static_cast<std::uint64_t>(
                            static_cast<std::uint32_t>(functionIndex(composed, inherent))),
                        "concrete Box<Player> keeps inherent dispatch");
                check(symbol != functionIndex(composed, namedImpl),
                      "concrete Box<Player> is not poisoned by generic origin");
            }
        }
        if (readWrap && namedImpl) {
            const std::vector<int> calls = callSymbolsNamed(readWrap, "Score");
            checkEq(calls.size(), 1, "ReadWrap<Player> has one Score call");
            if (!calls.empty()) {
                checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(calls[0])),
                        static_cast<std::uint64_t>(
                            static_cast<std::uint32_t>(functionIndex(composed, namedImpl))),
                        "unbounded enum payload carries Named provenance");
            }
        }
        if (concreteWrap && inherent && namedImpl) {
            const std::vector<int> calls = callSymbolsNamed(concreteWrap, "Score");
            checkEq(calls.size(), 1, "ConcreteWrap has one Score call");
            if (!calls.empty()) {
                const int symbol = calls[0];
                checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(symbol)),
                        static_cast<std::uint64_t>(
                            static_cast<std::uint32_t>(functionIndex(composed, inherent))),
                        "concrete Wrap<Player> keeps inherent dispatch");
                check(symbol != functionIndex(composed, namedImpl),
                      "concrete Wrap<Player> is not poisoned by generic origin");
            }
        }
        if (readNested && namedImpl) {
            const std::vector<int> calls = callSymbolsNamed(readNested, "Score");
            checkEq(calls.size(), 1, "ReadNested<Player> has one Score call");
            if (!calls.empty()) {
                checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(calls[0])),
                        static_cast<std::uint64_t>(
                            static_cast<std::uint32_t>(functionIndex(composed, namedImpl))),
                        "nested enum/struct provenance carries Named");
            }
        }
        for (const Function* fn : {outerRun, useOuter}) {
            if (!fn || !subImpl) continue;
            const std::vector<int> calls = callSymbolsNamed(fn, "SubM");
            checkEq(calls.size(), 1, "Outer SubM call present");
            if (!calls.empty()) {
                checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(calls[0])),
                        static_cast<std::uint64_t>(
                            static_cast<std::uint32_t>(functionIndex(composed, subImpl))),
                        "Outer<T: Sub> Inner<T> field retains Sub bound");
            }
        }
    }
    expectCode("multi-parameter generic field keeps own origin",
               "namespace Cross; public interface A { i32 AM(); } "
               "public interface B { i32 BM(); } "
               "public struct P1 { public i32 x; } public struct P2 { public i32 x; } "
               "impl A for P1 { i32 AM() => 1; } impl B for P2 { i32 BM() => 2; } "
               "public struct Pair<X, Y> { public X x; public Y y; } "
               "public i32 Read<TA: A, TB: B>(in Pair<TA, TB> p) => p.x.BM(); "
               "public i32 Main() { P1 a = P1(1); P2 b = P2(2); "
               "Pair<P1, P2> p = Pair::<P1, P2>(a, b); return Read::<P1, P2>(in p); }",
               "E0403");
}

void testDiagnosticsAndRetirement() {
    expectCode("nested struct declaration E0222",
               "namespace Bad; public i32 Main() { struct S { public i32 x; } return 0; }",
               "E0222");
    expectCode("nested interface declaration E0222",
               "namespace Bad; public struct S { public i32 x; interface I { i32 F(); } } "
               "public i32 Main() => 0;",
               "E0222");
    const std::string nestedHeaderRecovery = R"(
namespace NestedHeaderRecovery;
public struct S { interface I }
public i32 Main() => 0;
)";
    Diagnostics nestedHeaderDiags;
    Program nestedHeaderProgram = analyze(nestedHeaderRecovery, nestedHeaderDiags);
    check(hasCode(nestedHeaderDiags, "E0222"),
          "nested declaration without body reports E0222");
    check(findFree(nestedHeaderProgram, "Main") != nullptr,
          "nested declaration without body keeps following Main");
    check(!hasCode(nestedHeaderDiags, "E0200"),
          "nested declaration without body does not consume enclosing brace");
    const std::string nestedHeaderWithBodyRecovery = R"(
namespace NestedBodyRecovery;
public struct S { public i32 x; interface I { i32 F(); } }
public i32 Main() => 0;
)";
    Diagnostics nestedBodyDiags;
    Program nestedBodyProgram = analyze(nestedHeaderWithBodyRecovery, nestedBodyDiags);
    check(hasCode(nestedBodyDiags, "E0222"), "nested declaration with body reports E0222");
    check(findFree(nestedBodyProgram, "Main") != nullptr,
          "nested declaration with body keeps following Main");
    expectCode("nested enum declaration E0222",
               "namespace Bad; public i32 Main() { enum E { A, B } return 0; }",
               "E0222");
    expectCode("nested impl declaration E0222",
               "namespace Bad; public interface I { i32 F(); } "
               "public struct S { public i32 x; impl I for S { i32 F() => 1; } } "
               "public i32 Main() => 0;",
               "E0222");
    expectCode("impl modifier E0223",
               "namespace Bad; public interface I { i32 F(); } public struct S { public i32 x; } "
               "static impl I for S { i32 F() => 1; } public i32 Main() => 0;",
               "E0223");
    expectCode("interface export modifier E0223",
               "namespace Bad; export interface I { i32 F(); } public i32 Main() => 0;", "E0223");
    expectCode("interface as field E0234",
               "namespace Bad; public interface I { i32 F(); } public struct S { public I v; } "
               "public i32 Main() => 0;",
               "E0234");
    expectCode("interface as parameter E0234",
               "namespace Bad; public interface I { i32 F(); } public i32 Use(I v) => 0; "
               "public i32 Main() => 0;",
               "E0234");
    expectCode("interface as return E0234",
               "namespace Bad; public interface I { i32 F(); } public I Make() => 0; "
               "public i32 Main() => 0;",
               "E0234");
    expectCode("interface as generic argument E0234",
               "namespace Bad; public interface I { i32 F(); } public struct Box<U> { public U v; } "
               "public i32 Main() { Box<I> b = Box(0); return 0; }",
               "E0234");
    expectCode("interface cast E0234",
               "namespace Bad; public interface I { i32 F(); } "
               "public i32 Main() { i32 x = 1; i32 y = x as I; return 0; }",
               "E0234");
    expectCode("default buffer body invalid",
               "namespace Bad; using std; public interface I { i32 Len(in buffer b); "
               "i32 Bad(in buffer b) { drop b; return 0; } } "
               "public struct S { public i32 x; } impl I for S { i32 Len(in buffer b) => Buffer.Length(b); } "
               "public i32 Main() => 0;",
               "E0601");
    expectCode("impl buffer body invalid",
               "namespace Bad; using std; public interface I { void DropIt(in buffer b); } "
               "public struct S { public i32 x; } "
               "impl I for S { void DropIt(in buffer b) { drop b; } } public i32 Main() => 0;",
               "E0601");
    expectCode("interface export enum rejected",
               "namespace Bad; public interface I { i32 F(); } public enum Color { Red, Blue } "
               "impl I for Color { i32 F() => 0; } export Color GetColor() => Color.Red; "
               "public i32 Main() => 0;",
               "E0391");
    expectCode("interface export struct param rejected",
               "namespace Bad; using std; public interface I { i32 F(); } "
               "public struct S { public str name; } impl I for S { i32 F() => Str.Length(this.name); } "
               "export i32 Use(S s) => s.F(); public i32 Main() => 0;",
               "E0393");
    expectCode("interface extern enum rejected",
               "namespace Bad; public interface I { i32 F(); } public enum Color { Red, Blue } "
               "impl I for Color { i32 F() => 0; } extern(\"x.so\", \"x.dll\") void Native(Color c); "
               "public i32 Main() => 0;",
               "E0385");
    expectCode("interface export generic derived rejected",
               "namespace Bad; public interface I { i32 F(); } public struct Box<U> { public U v; } "
               "impl I for Box<i32> { i32 F() => this.v; } export i32 Use(Box<i32> b) => b.F(); "
               "public i32 Main() => 0;",
               "E0507");

    const std::string retiredCode = std::string("E02") + "10";
    expectNoCode("old unsupported interface/impl does not emit retired diagnostic",
                 "namespace Old; public impl Shape { } public interface Shape { } public i32 Main() => 0;",
                 retiredCode);
    expectNoCode("nested struct does not emit retired diagnostic",
                 "namespace Old; public i32 Main() { struct S { public i32 x; } return 0; }",
                 retiredCode);
    expectNoCode("interface diagnostics never emit retired diagnostic",
                 "namespace Old; public interface I { private i32 F(); } public i32 Main() => 0;",
                 retiredCode);
}

void testLinkNamesReachabilityAndAbi() {
    const std::string source = R"(
namespace CG;
public interface I { i32 F(); i32 Def() => this.F() + 1; }
public struct Used { public i32 x; }
public struct Unused { public i32 y; }
public struct Box<T> { public T V; }
impl I for Used { i32 F() => this.x; }
impl I for Unused { i32 F() => this.y; }
impl I for Box<i32> { i32 F() => this.V + 2; }
impl I for Box<i64> { i32 F() => this.V as i32; }
public interface IMain { i32 Main(); }
public struct Clash { public i32 z; }
impl IMain for Clash { i32 Main() => this.z; }
public i32 Use(in Used u) => u.Def() + I.F(u);
export i32 InterfaceApi(i32 x) {
    Used u = Used(x);
    Box<i32> b = Box::<i32>(x);
    Clash c = Clash(x);
    return Use(u) + b.F() + c.Main();
}
public i32 Main() {
    Used u = Used(3);
    Box<i32> b = Box::<i32>(4);
    Clash c = Clash(5);
    return u.F() + u.Def() + b.Def() + c.Main();
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "interface reachability source analyzes cleanly");
    if (diags.hasErrors()) {
        printErrors(diags);
        return;
    }
    const StructDef* used = structNamed(program, "Used");
    const StructDef* box32 = concreteStruct(program, "Box", {"i32"});
    const StructDef* box64 = concreteStruct(program, "Box", {"i64"});
    const StructDef* clash = structNamed(program, "Clash");
    check(used && box32 && box64 && clash, "reachability structs present");
    if (!(used && box32 && box64 && clash)) return;
    const Type usedType = concreteStructType(*used);
    const Type box32Type = concreteStructType(*box32);
    const Type box64Type = concreteStructType(*box64);
    const Type clashType = concreteStructType(*clash);
    const std::string usedF = interfaceImplLinkName(usedType, "CG.I", "F", program);
    const std::string usedDef = interfaceImplLinkName(usedType, "CG.I", "Def", program);
    const std::string unusedF =
        interfaceImplLinkName(concreteStructType(*structNamed(program, "Unused")), "CG.I", "F", program);
    const std::string box32F = interfaceImplLinkName(box32Type, "CG.I", "F", program);
    const std::string box64F = interfaceImplLinkName(box64Type, "CG.I", "F", program);
    const std::string clashMain = interfaceImplLinkName(clashType, "CG.IMain", "Main", program);
    check(usedF == "T7:CG.Used0:$tr4:CG.I$F", "non-generic impl link name exact");
    check(box32F == "T6:CG.Box1:I$tr4:CG.I$F", "generic instance impl link name exact");
    check(box32F != box64F, "generic instance impl link names distinct");
    check(usedF.find("$tr") != std::string::npos && box32F.find("$tr") != std::string::npos,
          "link names use $tr namespace");
    const Function* freeMain = findFree(program, "Main");
    check(freeMain != nullptr && freeMain->linkName() == "CG.Main",
          "free Main remains entry candidate");

    for (Target target : {Target::LinuxX64, Target::WindowsX64}) {
        const std::string targetName = target == Target::LinuxX64 ? "linux" : "windows";
        std::vector<std::string> exports;
        const std::set<std::string> symbols =
            codegenSymbols(program, target, false, targetName + " executable", &exports);
        check(exports.empty(), targetName + " executable exports nothing");
        check(symbols.count("CG.Main") == 1, targetName + " free Main emitted");
        check(symbols.count(usedF) == 1, targetName + " reachable impl emitted once");
        check(symbols.count(usedDef) == 1, targetName + " reachable default emitted once");
        check(symbols.count(box32F) == 1, targetName + " reachable generic instance impl emitted");
        check(symbols.count(clashMain) == 1, targetName + " reachable impl named Main emitted");
        check(symbols.count(unusedF) == 0, targetName + " unused impl absent");
        check(symbols.count(box64F) == 0, targetName + " unused generic instance impl absent");
        check(symbols.count(clashMain) == 1 && clashMain != "CG.Main",
              targetName + " impl method named Main distinct from free Main");

        std::vector<std::string> sharedExports;
        const std::set<std::string> sharedSymbols =
            codegenSymbols(program, target, true, targetName + " shared", &sharedExports);
        check(sharedExports.size() == 1 && sharedExports.front() == "InterfaceApi",
              targetName + " shared wrapper exports only plain InterfaceApi");
        check(sharedSymbols.count("CG.InterfaceApi") == 1,
              targetName + " shared wrapper emitted");
        check(sharedSymbols.count("CG.Main") == 0,
              targetName + " shared build excludes free Main");
        check(sharedSymbols.count(usedF) == 1 && sharedSymbols.count(usedDef) == 1 &&
                  sharedSymbols.count(box32F) == 1 && sharedSymbols.count(clashMain) == 1,
              targetName + " shared reachable impl/default symbols emitted");
        check(sharedSymbols.count(unusedF) == 0 && sharedSymbols.count(box64F) == 0,
              targetName + " shared unused impl symbols absent");
        for (const auto& exportName : sharedExports) {
            check(exportName.find("$tr") == std::string::npos,
                  targetName + " impl symbol not in shared exports");
        }
    }

    const std::string layoutSource = R"(
namespace Layout;
public interface Score { i32 Score(); }
public struct Small { public i32 A; public i32 B; }
public struct SmallPlain { public i32 A; public i32 B; }
public struct Pair { public i64 A; public i64 B; }
public struct PairPlain { public i64 A; public i64 B; }
public struct Triple { public i64 A; public i64 B; public i64 C; }
public struct TriplePlain { public i64 A; public i64 B; public i64 C; }
public enum Payload { None, One(i64), Pair(i64, i64) }
public enum PayloadPlain { None, One(i64), Pair(i64, i64) }
public struct HasPayload { public i32 Tag; public Payload Body; }
public struct HasPayloadPlain { public i32 Tag; public PayloadPlain Body; }
impl Score for Small { i32 Score() => this.A + this.B; }
impl Score for Pair { i32 Score() => (this.A + this.B) as i32; }
impl Score for Triple { i32 Score() => (this.A + this.B + this.C) as i32; }
impl Score for Payload { i32 Score() => match (this) { Payload.None => 0, else => 1, }; }
impl Score for HasPayload { i32 Score() => this.Tag + this.Body.Score(); }
public i32 Main() => 0;
)";
    Diagnostics layoutDiags;
    Program layout = analyze(layoutSource, layoutDiags);
    check(!layoutDiags.hasErrors(), "impl-bearing layout/ABI source analyzes cleanly");
    if (layoutDiags.hasErrors()) {
        printErrors(layoutDiags);
        return;
    }
    const StructDef* small = structNamed(layout, "Small");
    const StructDef* smallPlain = structNamed(layout, "SmallPlain");
    const StructDef* pair = structNamed(layout, "Pair");
    const StructDef* pairPlain = structNamed(layout, "PairPlain");
    const StructDef* triple = structNamed(layout, "Triple");
    const StructDef* triplePlain = structNamed(layout, "TriplePlain");
    const EnumDef* payload = enumNamed(layout, "Payload");
    const EnumDef* payloadPlain = enumNamed(layout, "PayloadPlain");
    const StructDef* hasPayload = structNamed(layout, "HasPayload");
    const StructDef* hasPayloadPlain = structNamed(layout, "HasPayloadPlain");
    check(small && smallPlain && pair && pairPlain && triple && triplePlain && payload &&
              payloadPlain && hasPayload && hasPayloadPlain,
          "layout structs/enums present");
    if (!(small && smallPlain && pair && pairPlain && triple && triplePlain && payload &&
          payloadPlain && hasPayload && hasPayloadPlain)) {
        return;
    }
    checkEq(small->size, 8, "impl Small size");
    checkEq(small->align, 4, "impl Small align");
    checkEq(small->size, smallPlain->size, "impl Small size unchanged from plain");
    checkEq(small->align, smallPlain->align, "impl Small align unchanged from plain");
    checkEq(pair->size, 16, "impl Pair size");
    checkEq(pair->align, 8, "impl Pair align");
    checkEq(pair->size, pairPlain->size, "impl Pair size unchanged");
    checkEq(triple->size, 24, "impl Triple size");
    checkEq(triple->align, 8, "impl Triple align");
    checkEq(triple->size, triplePlain->size, "impl Triple size unchanged");
    checkEq(std::uint64_t{payload->size}, std::uint64_t{payloadPlain->size}, "impl payload enum size unchanged");
    checkEq(std::uint64_t{payload->align}, std::uint64_t{payloadPlain->align}, "impl payload enum align unchanged");
    checkEq(hasPayload->size, hasPayloadPlain->size, "impl containing struct size unchanged");
    checkEq(hasPayload->align, hasPayloadPlain->align, "impl containing struct align unchanged");
    checkEq(payload->size, 24, "payload enum size");
    checkEq(hasPayload->size, 32, "containing struct size");
    checkEq(hasPayload->fields[0].offset, 0, "Tag offset");
    checkEq(hasPayload->fields[1].offset, 8, "Payload offset");
    check(hasPayload->fields[1].type.kind == Type::Kind::PayloadEnum &&
              hasPayload->fields[1].type.enumId == payload->id,
          "Payload field type retains payload enum id");

    checkSysV(abi::classifySysV(*small, layout), "impl Small SysV", 8, false,
              {abi::SysVClass::Integer}, 1, 0);
    checkSysV(abi::classifySysV(*smallPlain, layout), "plain Small SysV", 8, false,
              {abi::SysVClass::Integer}, 1, 0);
    checkSysV(abi::classifySysV(*pair, layout), "impl Pair SysV", 16, false,
              {abi::SysVClass::Integer, abi::SysVClass::Integer}, 2, 0);
    checkSysV(abi::classifySysV(*pairPlain, layout), "plain Pair SysV", 16, false,
              {abi::SysVClass::Integer, abi::SysVClass::Integer}, 2, 0);
    checkSysV(abi::classifySysV(*triple, layout), "impl Triple SysV", 24, true, {}, 0, 0);
    checkSysV(abi::classifySysV(*triplePlain, layout), "plain Triple SysV", 24, true, {}, 0, 0);
    checkSysV(abi::classifySysVAggregate(concreteEnumType(*payload), layout),
              "impl payload enum SysV", 24, true, {}, 0, 0);
    checkSysV(abi::classifySysVAggregate(concreteEnumType(*payloadPlain), layout),
              "plain payload enum SysV", 24, true, {}, 0, 0);
    checkSysV(abi::classifySysV(*hasPayload, layout), "impl containing struct SysV", 32, true, {}, 0, 0);
    checkSysV(abi::classifySysV(*hasPayloadPlain, layout), "plain containing struct SysV", 32, true, {}, 0, 0);
    checkWindows(abi::classifyWindows(*small, layout), "impl Small Windows", 8, true, false, false);
    checkWindows(abi::classifyWindows(*pair, layout), "impl Pair Windows", 16, false, true, true);
    checkWindows(abi::classifyWindows(*triple, layout), "impl Triple Windows", 24, false, true, true);
    checkWindows(abi::classifyWindowsAggregate(concreteEnumType(*payload), layout),
                 "impl payload enum Windows", 24, false, true, true);
    checkWindows(abi::classifyWindows(*hasPayload, layout), "impl containing struct Windows", 32,
                 false, true, true);
}

void testGenericInterfaceMethods() {
    const std::string source = R"(
namespace GenIface;
public interface Named { i32 Score(); }
public interface Calc {
    i32 Base() => 1;
    i32 Half<U>(U x) => this.Base() + 1;
    i32 Pick<U>(U x);
    i32 Helper<U>(U x) => 7;
    i32 Rec<U>(U x) => x == 0 ? 0 : this.Rec::<U>(x - 1);
    i32 Unused<U>(U x) => 9;
}
public struct Host { public i32 x; }
impl Calc for Host {
    i32 Pick<U>(U x) => this.x;
    i32 Helper<U>(U x) => this.x + 1;
}
public interface Identity { i32 Echo<U>(U x) => 0; }
public struct Fixed { public i32 x; }
impl Identity for Fixed { i32 Echo(i32 x) => this.x + x; }
public interface Bounded { i32 Use<U: Named>(in U v) => v.Score(); }
impl Bounded for Host {}
public struct Player { public i32 score; public i32 Score() => 9999; }
impl Named for Player { i32 Score() => this.score; }
public i32 Main() {
    Host h = Host(3);
    Fixed f = Fixed(2);
    Player p = Player(40);
    return h.Half(1) + h.Pick(2) + h.Helper(3) + h.Rec(1) + f.Echo(4) + h.Use(in p);
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "generic interface methods analyze cleanly");
    if (diags.hasErrors()) {
        printErrors(diags);
        return;
    }
    const StructDef* host = structNamed(program, "Host");
    const StructDef* fixed = structNamed(program, "Fixed");
    check(host && fixed, "generic interface concrete hosts present");
    if (!(host && fixed)) return;
    const Type hostType = concreteStructType(*host);
    const Type fixedType = concreteStructType(*fixed);

    const Function* halfClone = findImplMethod(program, "GenIface.Calc", "Host", "Half",
                                               MethodKind::SynthesizedDefault);
    const Function* pickClone = findImplMethod(program, "GenIface.Calc", "Host", "Pick",
                                               MethodKind::InterfaceImpl);
    const Function* helperClone = findImplMethod(program, "GenIface.Calc", "Host", "Helper",
                                                 MethodKind::InterfaceImpl);
    const Function* recClone = findImplMethod(program, "GenIface.Calc", "Host", "Rec",
                                              MethodKind::SynthesizedDefault);
    const Function* baseClone = findImplMethod(program, "GenIface.Calc", "Host", "Base",
                                               MethodKind::SynthesizedDefault);
    const Function* echoConcrete = findImplMethod(program, "GenIface.Identity", "Fixed", "Echo",
                                                  MethodKind::InterfaceImpl);
    const Function* useClone = findImplMethod(program, "GenIface.Bounded", "Host", "Use",
                                              MethodKind::SynthesizedDefault);
    check(halfClone && pickClone && helperClone && recClone && baseClone && echoConcrete && useClone,
          "generic interface default/override clones and non-generic default override present");
    if (!(halfClone && pickClone && helperClone && recClone && baseClone && echoConcrete &&
          useClone)) {
        return;
    }
    const std::string halfLink =
        interfaceImplLinkName(hostType, "GenIface.Calc", "Half", {Type::I32}, program);
    check(halfLink == interfaceImplLinkName(hostType, "GenIface.Calc", "Half", program) + "$mg1$I" &&
              halfLink.ends_with("$mg1$I"),
          "generic default clone link appends $mg suffix");
    check(halfClone->linkName() == halfLink && pickClone->linkName() ==
          interfaceImplLinkName(hostType, "GenIface.Calc", "Pick", {Type::I32}, program) &&
          helperClone->linkName() ==
          interfaceImplLinkName(hostType, "GenIface.Calc", "Helper", {Type::I32}, program) &&
          baseClone->linkName() == interfaceImplLinkName(hostType, "GenIface.Calc", "Base", program),
          "interface specialization and non-generic default link names");
    auto checkCloneMeta = [&](const Function* fn, const std::string& ownerName,
                              MethodKind kind) {
        check(fn->isMethod && !fn->isExport && fn->isInterfaceMethod() &&
                  fn->methodKind == kind && fn->ownerName == ownerName &&
                  fn->ownerId >= 0 && fn->interfaceId >= 0 && fn->implId >= 0 &&
                  !fn->implKey.empty() && fn->resolvedInterfaceName.find("GenIface.") == 0 &&
                  fn->params.size() >= 1 && fn->params[0].name == "this" &&
                  fn->params[0].mode == Mode::In && fn->methodTypeArgs.size() == 1 &&
                  fn->methodTypeArgs[0] == Type::I32 && fn->typeParams.empty(),
              ownerName + " generic interface clone metadata");
    };
    checkCloneMeta(halfClone, "Host", MethodKind::SynthesizedDefault);
    checkCloneMeta(pickClone, "Host", MethodKind::InterfaceImpl);
    checkCloneMeta(helperClone, "Host", MethodKind::InterfaceImpl);
    checkCloneMeta(recClone, "Host", MethodKind::SynthesizedDefault);
    check(halfClone->params.size() == 2 && halfClone->params[1].type == Type::I32,
          "generic default clone substitutes own parameter type");
    check(halfClone->params[0].type == hostType && recClone->params[0].type == hostType,
          "generic default clone receiver is concrete owner");
    check(echoConcrete->linkName() ==
              interfaceImplLinkName(fixedType, "GenIface.Identity", "Echo", program) &&
              echoConcrete->methodTypeArgs.empty(),
          "non-generic override of generic default keeps base link name");
    check(findImplMethod(program, "GenIface.Identity", "Fixed", "Echo",
                         MethodKind::SynthesizedDefault) == nullptr,
          "non-generic override suppresses generic default synthesis");
    check(findImplMethod(program, "GenIface.Calc", "Host", "Unused",
                         MethodKind::SynthesizedDefault) == nullptr,
          "unused generic interface method creates no clone");
    int halfCloneCount = 0;
    for (const auto& up : program.functions) {
        if (up && up->isMethod && up->resolvedInterfaceName == "GenIface.Calc" &&
            up->name == "Half") {
            ++halfCloneCount;
        }
    }
    checkEq(halfCloneCount, 1, "generic default clone cached once");
    const std::vector<int> recCalls = callSymbolsNamed(recClone, "Rec");
    checkEq(recCalls.size(), 1, "same-key generic default recursion has one call");
    if (!recCalls.empty()) {
        check(recCalls[0] == functionIndex(program, recClone),
              "same-key generic default recursion reuses clone");
    }
    const std::vector<int> baseCalls = callSymbolsNamed(halfClone, "Base");
    checkEq(baseCalls.size(), 1, "generic default self call records one Base call");
    if (!baseCalls.empty()) {
        check(baseCalls[0] == functionIndex(program, baseClone),
              "generic default self call resolves to synthesized default");
    }
    const std::vector<int> scoreCalls = callSymbolsNamed(useClone, "Score");
    checkEq(scoreCalls.size(), 1, "bounded generic default calls own bound method");
    const Function* namedPlayer = findImplMethod(program, "GenIface.Named", "Player", "Score");
    check(namedPlayer && !scoreCalls.empty() &&
              scoreCalls[0] == functionIndex(program, namedPlayer),
          "bounded own generic default dispatches to interface impl not inherent Score");

    check(!hasLinkName(program,
                       interfaceImplLinkName(hostType, "GenIface.Calc", "Half", {Type::Str},
                                             program)) &&
              hasLinkName(program, halfLink),
          "only used generic interface specialization exists");

    expectClean("alpha-normalized generic impl contract",
                "namespace Alpha; public interface I { i32 F<A>(A x); } public struct S { public i32 x; } "
                "impl I for S { i32 F<B>(B x) => 1; } public i32 Main() => 0;");
    expectCode("generic contract parameter type mismatch reports E0229",
               "namespace Alpha; public interface I { i32 F<A>(A x); } public struct S { public i32 x; } "
               "impl I for S { i64 F<B>(B x) => 1; } public i32 Main() => 0;",
               "E0229");
    expectCode("generic contract own count mismatch reports E0229",
               "namespace Alpha; public interface I { i32 F<A>(A x); } public struct S { public i32 x; } "
               "impl I for S { i32 F(i32 x) => 1; } public i32 Main() => 0;",
               "E0229");
    expectCode("generic contract stricter bounds report E0229",
               "namespace Alpha; public interface Base { i32 B(); } public interface Sub : Base { i32 S(); } "
               "public interface I { i32 F<U: Base>(U x) => 0; } public struct T { public i32 x; } "
               "impl Base for T { i32 B() => 1; } impl Sub for T { i32 S() => 2; } "
               "impl I for T { i32 F<U: Sub>(U x) => 1; } public i32 Main() => 0;",
               "E0229");
    expectClean("generic contract weaker bounds allowed",
                "namespace Alpha; public interface Base { i32 B(); } public interface Sub : Base { i32 S(); } "
                "public interface I { i32 F<U: Sub>(U x) => 0; } public struct T { public i32 x; } "
                "impl Base for T { i32 B() => 1; } impl Sub for T { i32 S() => 2; } "
                "impl I for T { i32 F<B: Base>(B x) => 1; } public i32 Main() => 0;");
    expectCode("generic override of non-generic default reports E0229",
               "namespace Alpha; public interface I { i32 F() => 0; } public struct S { public i32 x; } "
               "impl I for S { i32 F<U>() => 1; } public i32 Main() => 0;",
               "E0229");
    expectCode("non-generic override mapped type fails interface bounds",
               "namespace Alpha; public interface I { i32 F<U: Base>(in U x) => 0; } "
               "public interface Base { i32 B(); } public struct T { public i32 x; } "
               "impl Base for T { i32 B() => 1; } impl I for T { i32 F(in i32 x) => x; } "
               "public i32 Main() { T t = T(1); mut i32 v = 2; return t.F(in v); }",
               "E0229");
    expectClean("non-generic override maps own param to valid bounded type",
                "namespace Alpha; public interface I { i32 F<U: Base>(in U x) => 0; } "
                "public interface Base { i32 B(); } public struct T { public i32 x; } "
                "impl Base for T { i32 B() => this.x; } impl I for T { i32 F(in T t) => t.B(); } "
                "public i32 Main() { T t = T(1); T arg = T(2); return t.F(in arg) + t.F::<T>(in arg); }");
    expectCode("non-generic override repeated own param mismatch reports E0229",
               "namespace Alpha; public interface I { i32 F<U>(U a, U b) => 0; } "
               "public struct T { public i32 x; } impl I for T { i32 F(i32 a, str b) => 1; } "
               "public i32 Main() => 0;",
               "E0229");
    expectCode("non-generic override nested own param mismatch reports E0229",
               "namespace Alpha; public struct Pair<A, B> { public A a; public B b; } "
               "public interface I { i32 F<U>(Pair<U, U> p) => 0; } "
               "public struct T { public i32 x; } "
               "impl I for T { i32 F(Pair<i32, str> p) => 1; } public i32 Main() => 0;",
               "E0229");
    expectClean("non-generic override nested own param consistent",
                "namespace Alpha; public struct Pair<A, B> { public A a; public B b; } "
                "public interface I { i32 F<U>(Pair<U, U> p) => 0; } "
                "public struct T { public i32 x; } "
                "impl I for T { i32 F(Pair<i32, i32> p) => p.a; } "
                "public i32 Main() { T t = T(1); Pair<i32, i32> p = Pair::<i32, i32>(2, 3); "
                "return t.F(p) + t.F::<i32>(p); }");
    expectCode("non-generic override unused own param rejected",
               "namespace Alpha; public interface I { i32 F<U>() => 0; } "
               "public struct T { public i32 x; } impl I for T { i32 F() => 1; } "
               "public i32 Main() => 0;",
               "E0229");
    expectCode("non-generic override invalid mapped void rejected",
               "namespace Alpha; public interface I { i32 F<U>(in U x) => 0; } "
               "public struct T { public i32 x; } impl I for T { i32 F(in void x) => 1; } "
               "public i32 Main() => 0;",
               "E0229");
    expectCode("non-generic override return own param mismatch rejected",
               "namespace Alpha; public interface I { U Pick<U>(U x) => x; } "
               "public struct T { public i32 x; } impl I for T { i32 Pick(str x) => 1; } "
               "public i32 Main() => 0;",
               "E0229");
    expectCode("non-generic override explicit type arg mismatch",
               "namespace Alpha; public interface I { i32 Pick<U>(U x) => 0; } "
               "public struct T { public i32 x; } impl I for T { i32 Pick(str x) => 7; } "
               "public i32 Main() { T t = T(1); return t.Pick::<i32>(1); }",
               "E0310");
    expectCode("non-generic override Id explicit type arg mismatch",
               "namespace Alpha; public interface I { U Id<U>(U x) => x; } "
               "public struct T { public i32 x; } impl I for T { i32 Id(i32 x) => this.x; } "
               "public i32 Main() { T t = T(1); return t.Id::<str>(2); }",
               "E0310");
    expectCode("non-generic override Id implicit arg mismatch",
               "namespace Alpha; public interface I { U Id<U>(U x) => x; } "
               "public struct T { public i32 x; } impl I for T { i32 Id(i32 x) => this.x; } "
               "public i32 Main() { T t = T(1); return t.Id(\"x\"); }",
               "E0310");
    expectClean("non-generic override Id matching explicit and inferred",
                "namespace Alpha; public interface I { U Id<U>(U x) => x; } "
                "public struct T { public i32 x; } impl I for T { i32 Id(i32 x) => this.x; } "
                "public i32 Main() { T t = T(1); return t.Id(2) + t.Id::<i32>(3); }");
    expectClean("non-generic override Pick matching explicit and inferred",
                "namespace Alpha; public interface I { i32 Pick<U>(U x) => 0; } "
                "public struct T { public i32 x; } impl I for T { i32 Pick(str x) => 7; } "
                "public i32 Main() { T t = T(1); return t.Pick(\"a\") + t.Pick::<str>(\"b\"); }");
    expectCode("non-generic override nested Box call mismatch",
               "namespace Alpha; public struct Box<T> { public T V; } "
               "public interface I { i32 F<U>(Box<U> b) => 0; } "
               "public struct T { public i32 x; } impl I for T { i32 F(Box<i32> b) => b.V; } "
               "public i32 Main() { T t = T(1); Box<str> b = Box::<str>(\"x\"); return t.F(b); }",
               "E0310");
    expectCode("non-generic override bounded implicit arg mismatch",
               "namespace Alpha; public interface Base { i32 B(); } "
               "public struct P { public i32 v; } public struct Q { public i32 v; } "
               "impl Base for P { i32 B() => this.v; } impl Base for Q { i32 B() => this.v; } "
               "public interface I { i32 F<U: Base>(in U x) => 0; } public struct T { public i32 x; } "
               "impl I for T { i32 F(in P p) => p.B(); } "
               "public i32 Main() { T t = T(1); Q q = Q(2); return t.F(in q); }",
               "E0310");

    expectFileCode("generic interface method out of scope",
                   {"namespace Lib; public interface I { i32 F<U>(U x); } public struct S { public i32 x; } "
                    "impl I for S { i32 F<U>(U x) => this.x; }",
                    "namespace App; public i32 Main() { Lib.S s = Lib.S(1); return s.F(2); }"},
                   "E0232");
    expectFileClean("generic interface method cross-namespace using",
                    {"namespace LibGen; public interface Named { i32 Score(); } "
                     "public interface Calc { i32 Use<U: Named>(in U v) => v.Score() + 1; } "
                     "public struct S { public i32 x; } "
                     "impl Named for S { i32 Score() => this.x; } impl Calc for S {}",
                     "namespace AppGen; using LibGen; public i32 Main() { "
                     "S s = S(1); return s.Use(in s) + Calc.Use::<S>(in s, in s); }"});
    expectFileCode("private generic interface method cross-namespace",
                   {"namespace Priv; private interface Hidden { i32 F<U>(U x); } public struct S { public i32 x; } "
                    "impl Hidden for S { i32 F<U>(U x) => this.x; }",
                    "namespace App; using Priv; public i32 Main() { S s = S(1); return s.F(2); }"},
                   "E0404");
}

void testInterfaceConstMethods() {
    auto methodNamed = [](const InterfaceDef* def, std::string_view name) -> const Function* {
        if (!def) return nullptr;
        for (const auto& method : def->methods) {
            if (method && method->name == name) return method.get();
        }
        return nullptr;
    };
    const std::string source = R"(
namespace ConstIface;
public struct Buf<const N: i32> {
    public [i32; N] Data;
    public i32 Len() => N;
}
public struct Box<T> { public T Value; }
public interface I {
    i32 Arr<const N: i32>(in [i32; N] a);
    i32 ExprArr<const N: i32>(in [i32; N * 2] a);
    i32 ExprBuf<const N: i32>(Buf<N * 2 + 1> b);
    i32 Tern<const N: i32>(Buf<((N > 0) ? N + 1 : 0)> b);
    i32 Unused<const N: i32>() => N;
    i32 Self<const N: i32>(in [i32; N] a) => this.Arr(a) + this.Unused::<N>();
    i32 Rec<const N: i32>(i32 x) => x <= 0 ? N : this.Rec::<N>(x - 1) + 1;
    i32 Never<const N: i32>() => N;
    i32 MapArr<const N: i32>(in [i32; N] a) => N;
    i32 MapNested<const N: i32>(Box<Buf<N>> b) => N;
    i32 MapMixed<T, const N: i32>(Box<T> b, in [i32; N] a) => N;
    Buf<N> MapReturn<const N: i32>() => Buf::<N>([0; N]);
    mut i32 Bump<const N: i32>() => N;
}
public struct S { public i32 x; }
impl I for S {
    i32 Arr<const M: i32>(in [i32; M] a) => M;
    i32 ExprArr<const M: i32>(in [i32; M * 2] a) => M;
    i32 ExprBuf<const M: i32>(Buf<M * 2 + 1> b) => M;
    i32 Tern<const M: i32>(Buf<((M > 0) ? M + 1 : 0)> b) => M;
    i32 MapArr(in [i32; 2] a) => 2;
    i32 MapNested(Box<Buf<3>> b) => 3;
    i32 MapMixed(Box<i32> b, in [i32; 2] a) => 2;
    Buf<2> MapReturn() => Buf::<2>([5, 6]);
    mut i32 Bump<const M: i32>() => M;
}
public i32 Main() {
    mut S s = S(1);
    [i32; 2] two = [1, 2];
    [i32; 4] four = [1, 2, 3, 4];
    Buf<5> five = Buf::<5>([1, 2, 3, 4, 5]);
    Buf<3> three = Buf::<3>([1, 2, 3]);
    Box<Buf<3>> nested = Box::<Buf<3>>(three);
    Box<i32> bi = Box::<i32>(7);
    i32 a = s.Arr(two);
    i32 b = s.Arr::<2>(two);
    i32 c = s.Self(two);
    i32 d = s.Rec::<3>(2);
    s.ExprArr::<2>(four);
    s.ExprBuf::<2>(five);
    s.Tern::<2>(three);
    s.MapArr(two);
    s.MapArr::<2>(two);
    s.MapNested(nested);
    s.MapNested::<3>(nested);
    s.MapMixed(bi, two);
    s.MapMixed::<i32, 2>(bi, two);
    Buf<2> made = s.MapReturn::<2>();
    mut i32 bumped = s.Bump::<2>();
    return a + b + c + d + made.Len() + bumped;
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "const interface methods source analyzes cleanly");
    if (diags.hasErrors()) {
        printErrors(diags);
    } else {
        const InterfaceDef* iface = interfaceNamed(program, "I");
        check(iface != nullptr, "const interface registered");
        if (iface) {
            const Function* arr = methodNamed(iface, "Arr");
            const Function* exprArr = methodNamed(iface, "ExprArr");
            const Function* exprBuf = methodNamed(iface, "ExprBuf");
            const Function* tern = methodNamed(iface, "Tern");
            check(arr && arr->typeParams.size() == 1 && arr->typeParams[0].isConst &&
                      arr->typeParams[0].constType == Type::I32,
                  "interface const own parameter retains i32 kind");
            if (exprArr && exprArr->params.size() >= 2) {
                const Type& type = exprArr->params[1].type;
                check(type.isArray() && type.arrayLength == 0 && type.arrayLengthExpr &&
                          type.arrayLengthHasConstParam && type.arrayElement() == Type::I32,
                      "symbolic array signature stays deferred with pending flag");
                if (type.arrayLengthExpr) {
                    const Expr& length = *type.arrayLengthExpr;
                    check(length.kind == Expr::Kind::Binary && length.op == TokenKind::Star &&
                              length.a && length.a->kind == Expr::Kind::Var &&
                              length.a->name == "N" && length.b &&
                              length.b->kind == Expr::Kind::IntLit && length.b->intValue == 2,
                          "deferred array length retains N * 2 expression");
                }
            } else {
                check(false, "ExprArr signature params present");
            }
            if (exprBuf && exprBuf->params.size() >= 2) {
                const Type& type = exprBuf->params[1].type;
                check(type.kind == Type::Kind::Struct && type.structId < 0 &&
                          type.name == "ConstIface.Buf" && type.hasExplicitTypeArgs &&
                          type.typeArgs.size() == 1 && type.typeArgs[0].isConstExpr() &&
                          type.typeArgs[0].constArgHasConstParam &&
                          type.typeArgs[0].constArgExpr,
                      "symbolic generic argument produces qualified placeholder with pending ConstExpr");
                if (type.typeArgs.size() == 1 && type.typeArgs[0].constArgExpr) {
                    const Expr& expr = *type.typeArgs[0].constArgExpr;
                    check(expr.kind == Expr::Kind::Binary && expr.op == TokenKind::Plus &&
                              expr.a && expr.a->kind == Expr::Kind::Binary &&
                              expr.a->op == TokenKind::Star && expr.a->a &&
                              expr.a->a->kind == Expr::Kind::Var && expr.a->a->name == "N" &&
                              expr.a->b && expr.a->b->kind == Expr::Kind::IntLit &&
                              expr.a->b->intValue == 2 && expr.b &&
                              expr.b->kind == Expr::Kind::IntLit && expr.b->intValue == 1,
                          "deferred generic argument retains N * 2 + 1 expression");
                }
            } else {
                check(false, "ExprBuf signature params present");
            }
            if (tern && tern->params.size() >= 2 && tern->params[1].type.typeArgs.size() == 1) {
                const Type& arg = tern->params[1].type.typeArgs[0];
                check(arg.isConstExpr() && arg.constArgHasConstParam && arg.constArgExpr &&
                          arg.constArgExpr->kind == Expr::Kind::Ternary &&
                          arg.constArgExpr->a &&
                          arg.constArgExpr->a->kind == Expr::Kind::Binary &&
                          arg.constArgExpr->a->op == TokenKind::Gt &&
                          arg.constArgExpr->a->a &&
                          arg.constArgExpr->a->a->kind == Expr::Kind::Var &&
                          arg.constArgExpr->a->a->name == "N" &&
                          arg.constArgExpr->b && arg.constArgExpr->b->kind == Expr::Kind::Binary &&
                          arg.constArgExpr->b->op == TokenKind::Plus &&
                          arg.constArgExpr->b->a &&
                          arg.constArgExpr->b->a->kind == Expr::Kind::Var &&
                          arg.constArgExpr->b->a->name == "N",
                      "deferred ternary const expression retains AST shape");
            } else {
                check(false, "Tern signature ConstExpr present");
            }
            const Function* never = methodNamed(iface, "Never");
            check(never && never->typeParams.size() == 1 && never->typeParams[0].isConst,
                  "unused const interface default template recorded");
        }
        const ImplDef* impl = nullptr;
        for (const auto& up : program.impls) {
            if (up && up->interfaceName == "I" && up->targetName == "S") {
                impl = up.get();
                break;
            }
        }
        check(impl != nullptr, "const interface impl template present");
        if (impl) {
            const Function* implExprBuf = nullptr;
            const Function* implMapArr = nullptr;
            const Function* implMapNested = nullptr;
            const Function* implMapMixed = nullptr;
            const Function* implMapReturn = nullptr;
            for (const auto& method : impl->methods) {
                if (!method) continue;
                if (method->name == "ExprBuf") implExprBuf = method.get();
                if (method->name == "MapArr") implMapArr = method.get();
                if (method->name == "MapNested") implMapNested = method.get();
                if (method->name == "MapMixed") implMapMixed = method.get();
                if (method->name == "MapReturn") implMapReturn = method.get();
            }
            check(implExprBuf && implExprBuf->typeParams.size() == 1 &&
                      implExprBuf->typeParams[0].isConst &&
                      implExprBuf->params.size() >= 2 &&
                      implExprBuf->params[1].type.typeArgs.size() == 1 &&
                      implExprBuf->params[1].type.typeArgs[0].isConstExpr() &&
                      implExprBuf->params[1].type.typeArgs[0].constArgHasConstParam,
                  "impl const generic template keeps deferred ConstExpr signature");
            if (implExprBuf && implExprBuf->params.size() >= 2 &&
                implExprBuf->params[1].type.typeArgs.size() == 1 &&
                implExprBuf->params[1].type.typeArgs[0].constArgExpr) {
                const Expr& expr = *implExprBuf->params[1].type.typeArgs[0].constArgExpr;
                check(expr.kind == Expr::Kind::Binary && expr.op == TokenKind::Plus &&
                          expr.a && expr.a->kind == Expr::Kind::Binary &&
                          expr.a->op == TokenKind::Star && expr.a->a &&
                          expr.a->a->kind == Expr::Kind::Var && expr.a->a->name == "M",
                      "impl template retains renamed M expression");
            }
            check(implMapArr && implMapArr->params.size() >= 2 &&
                      implMapArr->params[1].type.isArray() &&
                      implMapArr->params[1].type.arrayLength == 2 &&
                      !implMapArr->params[1].type.arrayLengthExpr &&
                      !implMapArr->params[1].type.arrayLengthHasConstParam,
                  "non-generic array override signature is concrete");
            check(implMapNested && implMapNested->params.size() >= 2 &&
                      typeName(implMapNested->params[1].type) == "Box<Buf<3>>",
                  "non-generic nested Buf override maps N from concrete type");
            check(implMapMixed && implMapMixed->params.size() >= 3 &&
                      typeName(implMapMixed->params[1].type) == "Box<i32>" &&
                      implMapMixed->params[2].type.isArray() &&
                      implMapMixed->params[2].type.arrayLength == 2,
                  "non-generic mixed type/const override signature is concrete");
            check(implMapReturn && typeName(implMapReturn->returnType) == "Buf<2>" &&
                      implMapReturn->returnType.typeArgs.size() == 1 &&
                      implMapReturn->returnType.typeArgs[0].isConstInt() &&
                      implMapReturn->returnType.typeArgs[0].constValue == 2,
                  "non-generic return mapping produces concrete const argument");
        }
        const StructDef* host = structNamed(program, "S");
        check(host != nullptr, "const interface host struct present");
        if (host) {
            const Type hostType = concreteStructType(*host);
            const Function* arrClone =
                findImplMethod(program, "ConstIface.I", "S", "Arr", MethodKind::InterfaceImpl);
            const Function* recClone =
                findImplMethod(program, "ConstIface.I", "S", "Rec", MethodKind::SynthesizedDefault);
            const Function* selfClone =
                findImplMethod(program, "ConstIface.I", "S", "Self", MethodKind::SynthesizedDefault);
            const Function* unusedClone =
                findImplMethod(program, "ConstIface.I", "S", "Unused",
                               MethodKind::SynthesizedDefault);
            const Function* bumpClone =
                findImplMethod(program, "ConstIface.I", "S", "Bump", MethodKind::InterfaceImpl);
            const Function* mapArr = findImplMethod(program, "ConstIface.I", "S", "MapArr");
            const Function* mapNested = findImplMethod(program, "ConstIface.I", "S", "MapNested");
            const Function* mapMixed = findImplMethod(program, "ConstIface.I", "S", "MapMixed");
            const Function* mapReturn = findImplMethod(program, "ConstIface.I", "S", "MapReturn");
            const Function* mainFn = findFree(program, "Main");
            check(arrClone && recClone && selfClone && unusedClone && bumpClone && mapArr &&
                      mapNested && mapMixed && mapReturn && mainFn,
                  "const interface clones and non-generic overrides present");
            const std::string arrLink = interfaceImplLinkName(
                hostType, "ConstIface.I", "Arr", {Type::constInt(2)}, program);
            const std::string recLink = interfaceImplLinkName(
                hostType, "ConstIface.I", "Rec", {Type::constInt(3)}, program);
            const std::string neverLink = interfaceImplLinkName(
                hostType, "ConstIface.I", "Never", {Type::constInt(2)}, program);
            const std::string arrFourLink = interfaceImplLinkName(
                hostType, "ConstIface.I", "Arr", {Type::constInt(4)}, program);
            check(arrLink ==
                      interfaceImplLinkName(hostType, "ConstIface.I", "Arr", program) + "$mg1$K2:" &&
                      arrLink.ends_with("$mg1$K2:") && recLink.ends_with("$mg1$K3:"),
                  "const interface specialization links use K encoding");
            if (arrClone) {
                check(arrClone->linkName() == arrLink && arrClone->methodTypeArgs.size() == 1 &&
                          arrClone->methodTypeArgs[0] == Type::constInt(2) &&
                          arrClone->typeParams.empty(),
                      "Arr clone records concrete const method argument and K link");
                check(arrClone->params.size() == 2 && arrClone->params[1].type.isArray() &&
                          arrClone->params[1].type.arrayLength == 2 &&
                          !arrClone->params[1].type.arrayLengthExpr &&
                          !arrClone->params[1].type.arrayLengthHasConstParam,
                      "Arr clone resolves concrete array signature");
            }
            if (recClone) {
                const std::vector<int> recCalls = callSymbolsNamed(recClone, "Rec");
                checkEq(recCalls.size(), 1, "same-value const default recursion call count");
                if (!recCalls.empty()) {
                    check(recCalls[0] == functionIndex(program, recClone),
                          "same-value const default recursion reuses clone");
                }
            }
            if (unusedClone) {
                check(unusedClone->linkName() ==
                          interfaceImplLinkName(hostType, "ConstIface.I", "Unused",
                                                {Type::constInt(2)}, program),
                      "default Unused clone instantiated from explicit self call");
            }
            if (bumpClone) {
                check(bumpClone->mutatesReceiver && bumpClone->params[0].mode == Mode::Ref &&
                          bumpClone->linkName() ==
                              interfaceImplLinkName(hostType, "ConstIface.I", "Bump",
                                                    {Type::constInt(2)}, program),
                      "mut const interface clone keeps mut receiver mode");
            }
            check(!hasLinkName(program, neverLink) && !hasLinkName(program, arrFourLink),
                  "unused const specializations and methods stay absent");
            if (mapArr && mapNested && mapMixed && mapReturn && mainFn) {
                auto checkStoredCalls = [&](std::string_view callName, const Function* target,
                                            std::size_t count) {
                    const std::vector<int> symbols = callSymbolsNamed(mainFn, callName);
                    checkEq(symbols.size(), count,
                            "const interface stored-binding " + std::string(callName) +
                                " call count");
                    for (const int symbol : symbols) {
                        checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(symbol)),
                                static_cast<std::uint64_t>(
                                    static_cast<std::uint32_t>(functionIndex(program, target))),
                                "const interface stored-binding " + std::string(callName) +
                                    " targets override");
                    }
                };
                checkStoredCalls("Arr", arrClone, 2);
                checkStoredCalls("MapArr", mapArr, 2);
                checkStoredCalls("MapNested", mapNested, 2);
                checkStoredCalls("MapMixed", mapMixed, 2);
                checkStoredCalls("MapReturn", mapReturn, 1);
                checkStoredCalls("Bump", bumpClone, 1);
                const std::vector<const Expr*> returnCalls = callsNamed(mainFn, "MapReturn");
                check(returnCalls.size() == 1 && returnCalls[0]->hasExplicitTypeArgs &&
                          returnCalls[0]->typeArgs.size() == 1 &&
                          returnCalls[0]->typeArgs[0] == Type::constInt(2),
                      "non-generic return-mapped override call records explicit const argument");
                check(mapArr->methodTypeArgs.empty() && mapNested->methodTypeArgs.empty() &&
                          mapMixed->methodTypeArgs.empty() && mapReturn->methodTypeArgs.empty(),
                      "non-generic overrides keep empty specialization arguments");
            }
            int arrCloneCount = 0;
            for (const auto& up : program.functions) {
                if (up && up->isMethod && up->resolvedInterfaceName == "ConstIface.I" &&
                    up->ownerName == "S" && up->name == "Arr") {
                    ++arrCloneCount;
                }
            }
            checkEq(arrCloneCount, 1, "inferred and explicit const call share cached clone");
            for (const Target target : {Target::LinuxX64, Target::WindowsX64}) {
                const std::string targetName = target == Target::LinuxX64 ? "linux" : "windows";
                std::vector<std::string> exports;
                const std::set<std::string> symbols =
                    codegenSymbols(program, target, false, targetName + " const interface",
                                   &exports);
                check(exports.empty(), targetName + " const interface executable exports nothing");
                check(symbols.count("ConstIface.Main") == 1, targetName + " const interface Main");
                check(arrClone && symbols.count(arrClone->linkName()) == 1 &&
                          mapArr && symbols.count(mapArr->linkName()) == 1 &&
                          recClone && symbols.count(recClone->linkName()) == 1 &&
                          bumpClone && symbols.count(bumpClone->linkName()) == 1,
                      targetName + " reachable const interface symbols emitted once");
                check(symbols.count(neverLink) == 0 && symbols.count(arrFourLink) == 0,
                      targetName + " unused const interface symbols absent");
            }
        }
    }

    expectClean("alpha-equivalent renamed const interface contract",
                "namespace Alpha; public struct Buf<const N: i32> { public [i32; N] D; } "
                "public interface I { i32 F<const N: i32>(Buf<N * 2 + 1> b); } "
                "public struct S { public i32 x; } "
                "impl I for S { i32 F<const M: i32>(Buf<M * 2 + 1> b) => M; } "
                "public i32 Main() => 0;");
    expectCode("const interface contract kind mismatch",
               "namespace Bad; public interface I { i32 F<const N: i32>() => N; } "
               "public struct S { public i32 x; } impl I for S { i32 F<U>() => 0; } "
               "public i32 Main() => 0;",
               "E0229");
    expectCode("const interface contract expression shape mismatch",
               "namespace Bad; public struct Buf<const N: i32> { public [i32; N] D; } "
               "public interface I { i32 F<const N: i32>(Buf<N + 1> b); } "
               "public struct S { public i32 x; } "
               "impl I for S { i32 F<const M: i32>(Buf<1 + M> b) => M; } "
               "public i32 Main() => 0;",
               "E0229");
    expectCode("non-invertible non-generic const override rejected",
               "namespace Bad; public struct Buf<const N: i32> { public [i32; N] D; } "
               "public interface I { i32 F<const N: i32>(Buf<N * 2> b) => N; } "
               "public struct S { public i32 x; } impl I for S { i32 F(Buf<4> b) => 2; } "
               "public i32 Main() => 0;",
               "E0229");
    expectCode("conflicting repeated const override mapping rejected",
               "namespace Bad; public interface I { i32 F<const N: i32>(in [i32; N] a, "
               "in [i32; N] b) => N; } public struct S { public i32 x; } "
               "impl I for S { i32 F(in [i32; 2] a, in [i32; 3] b) => 0; } "
               "public i32 Main() => 0;",
               "E0229");
    expectCode("unmapped const override parameter rejected",
               "namespace Bad; public interface I { i32 F<const N: i32>() => N; } "
               "public struct S { public i32 x; } impl I for S { i32 F() => 1; } "
               "public i32 Main() => 0;",
               "E0229");
    expectCode("non-generic override of generic const required rejected",
               "namespace Bad; public interface I { i32 F<const N: i32>(in [i32; N] a); } "
               "public struct S { public i32 x; } "
               "impl I for S { i32 F(in [i32; 2] a) => 0; } "
               "public i32 Main() => 0;",
               "E0229");
    expectCode("generic const override of non-generic default rejected",
               "namespace Bad; public interface I { i32 F() => 0; } "
               "public struct S { public i32 x; } "
               "impl I for S { i32 F<const N: i32>() => 1; } public i32 Main() => 0;",
               "E0229");
    expectCode("const interface explicit arity mismatch",
               "namespace Bad; public interface I { i32 F<const N: i32>(in [i32; N] a) => N; } "
               "public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(0); [i32; 2] a = [1, 2]; return s.F::<2, 3>(a); }",
               "E0502");
    expectCode("const interface explicit type argument for const position",
               "namespace Bad; public interface I { i32 F<const N: i32>() => N; } "
               "public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(1); return s.F::<i32>(); }",
               "E0901");
    expectCode("const interface explicit const argument for type position",
               "namespace Bad; public interface I { i32 Pick<U>(U x) => 0; } "
               "public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(1); return s.Pick::<3>(1); }",
               "E0901");
    expectCode("const interface explicit invalid expression",
               "namespace Bad; public interface I { i32 F<const N: i32>() => N; } "
               "public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(1); return s.F::<1 / 0>(); }",
               "E0901");
    expectCode("const interface explicit nonconstant argument",
               "namespace Bad; public interface I { i32 F<const N: i32>() => N; } "
               "public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(1); i32 x = 2; return s.F::<x>(); }",
               "E0901");
    expectCode("const interface explicit out-of-range argument",
               "namespace Bad; public interface I { i32 F<const N: i32>() => N; } "
               "public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(1); return s.F::<2147483648>(); }",
               "E0901");
    expectCode("const interface boolean result const argument rejected",
               "namespace Bad; public struct Buf<const N: i32> { public [i32; N] D; } "
               "public interface I { i32 F<const N: i32>(Buf<(N > 0)> b) => 0; } "
               "public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(0); [i32; 1] a = [0]; Buf<1> b = Buf::<1>(a); "
               "return s.F::<2>(b); }",
               "E0901");
    expectCode("const interface missing inference on unused parameter",
               "namespace Bad; public interface I { i32 F<const N: i32>() => N; } "
               "public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(0); return s.F(); }",
               "E0902");
    expectCode("const interface missing inference on return-only parameter",
               "namespace Bad; public struct Buf<const N: i32> { public [i32; N] D; } "
               "public interface I { Buf<N> Make<const N: i32>() => Buf::<N>([0; N]); } "
               "public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(0); s.Make(); return 0; }",
               "E0902");
    expectCode("const interface non-invertible inference pattern",
               "namespace Bad; public struct Buf<const N: i32> { public [i32; N] D; } "
               "public interface I { i32 Half<const N: i32>(Buf<N * 2> b) => N; } "
               "public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(0); [i32; 4] a = [1, 2, 3, 4]; "
               "Buf<4> b = Buf::<4>(a); return s.Half(b); }",
               "E0902");
    expectCode("const interface conflicting inferred values",
               "namespace Bad; public interface I { i32 F<const N: i32>(in [i32; N] a, "
               "in [i32; N] b) => N; } public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(0); [i32; 2] a = [1, 2]; [i32; 3] b = [1, 2, 3]; "
               "return s.F(a, b); }",
               "E0903");
    expectCode("stored const binding explicit mismatch",
               "namespace Bad; public interface I { i32 F<const N: i32>(in [i32; N] a) => N; } "
               "public struct S { public i32 x; } "
               "impl I for S { i32 F(in [i32; 2] a) => 2; } "
               "public i32 Main() { S s = S(0); [i32; 2] a = [1, 2]; return s.F::<3>(a); }",
               "E0310");
    expectCode("stored const binding inferred mismatch",
               "namespace Bad; public interface I { i32 F<const N: i32>(in [i32; N] a) => N; } "
               "public struct S { public i32 x; } "
               "impl I for S { i32 F(in [i32; 2] a) => 2; } "
               "public i32 Main() { S s = S(0); [i32; 3] a = [1, 2, 3]; return s.F(a); }",
               "E0310");
    expectCode("const interface concrete zero array length",
               "namespace Bad; public interface I { i32 F<const N: i32>(in [i32; N] a) => N; } "
               "public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(0); [i32; 1] a = [0]; return s.F::<0>(a); }",
               "E0700");
    expectCode("const interface concrete negative array length",
               "namespace Bad; public interface I { i32 F<const N: i32>(in [i32; N] a) => N; } "
               "public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(0); [i32; 1] a = [0]; return s.F::<-2>(a); }",
               "E0700");
    expectCode("const interface growing recursion rejected",
               "namespace Bad; public interface I { i32 Loop<const N: i32>() => "
               "this.Loop::<N + 1>(); } public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(0); return s.Loop::<1>(); }",
               "E0506");
    expectCode("const interface invalid parameter kind",
               "namespace Bad; public interface I { i32 F<const N: i64>() => 0; } "
               "public i32 Main() => 0;",
               "E0900");
    expectCode("const interface missing parameter type",
               "namespace Bad; public interface I { i32 F<const N>() => 0; } "
               "public i32 Main() => 0;",
               "E0900");
    expectCode("const interface mut receiver on immutable receiver rejected",
               "namespace Bad; public interface I { mut i32 Bump<const N: i32>() => N; } "
               "public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(0); return s.Bump::<2>(); }",
               "E0405");
    expectCode("const interface mut receiver on rvalue rejected",
               "namespace Bad; public interface I { mut i32 Bump<const N: i32>() => N; } "
               "public struct S { public i32 x; } impl I for S {} "
               "private S Make() => S(0); public i32 Main() { return Make().Bump::<2>(); }",
               "E0406");
    expectCode("const interface impl parameter mode mismatch rejected",
               "namespace Bad; public interface I { i32 F<const N: i32>(in [i32; N] a) => N; } "
               "public struct S { public i32 x; } "
               "impl I for S { i32 F([i32; 2] a) => 2; } public i32 Main() => 0;",
               "E0229");

    Diagnostics filesDiags;
    Program constFiles = analyzeFiles({
        "namespace ConstLib; public const i32 Base = 3; public const i32 Offset = 2;",
        "namespace IfaceNs; using ConstLib; public interface I { "
        "i32 Imported<const N: i32>(in [i32; N + Base] a) => N + Base; "
        "i32 Qualified<const N: i32>(in [i32; ConstLib.Offset + N] a) => N; } "
        "public struct S { public i32 x; } impl I for S {}",
        "namespace App; using IfaceNs; public i32 Main() { S s = S(1); "
        "[i32; 5] a = [1, 2, 3, 4, 5]; return s.Imported::<2>(a) + s.Qualified::<3>(a); }",
    }, filesDiags);
    check(!filesDiags.hasErrors(), "cross-namespace symbolic const expressions analyze cleanly");
    if (filesDiags.hasErrors()) {
        printErrors(filesDiags);
    } else {
        const InterfaceDef* iface = interfaceNamed(constFiles, "I");
        const Function* importedTmpl = methodNamed(iface, "Imported");
        const Function* qualifiedTmpl = methodNamed(iface, "Qualified");
        check(importedTmpl && importedTmpl->params.size() >= 2 &&
                  importedTmpl->params[1].type.isArray() &&
                  importedTmpl->params[1].type.arrayLengthHasConstParam &&
                  importedTmpl->params[1].type.arrayLengthExpr,
              "imported constant expression stays symbolic on interface template");
        if (importedTmpl && importedTmpl->params.size() >= 2 &&
            importedTmpl->params[1].type.arrayLengthExpr) {
            const Expr& expr = *importedTmpl->params[1].type.arrayLengthExpr;
            check(expr.kind == Expr::Kind::Binary && expr.op == TokenKind::Plus &&
                      expr.a && expr.a->kind == Expr::Kind::Var && expr.a->name == "N" &&
                      expr.b && expr.b->kind == Expr::Kind::Var && expr.b->name == "Base",
                  "imported constant name remains in deferred expression");
        }
        check(qualifiedTmpl && qualifiedTmpl->params.size() >= 2 &&
                  qualifiedTmpl->params[1].type.isArray() &&
                  qualifiedTmpl->params[1].type.arrayLengthHasConstParam,
              "qualified constant expression stays symbolic on interface template");
        const Function* importedClone =
            findImplMethod(constFiles, "IfaceNs.I", "S", "Imported",
                           MethodKind::SynthesizedDefault);
        const Function* qualifiedClone =
            findImplMethod(constFiles, "IfaceNs.I", "S", "Qualified",
                           MethodKind::SynthesizedDefault);
        check(importedClone && importedClone->namespaceName == "IfaceNs" &&
                  !importedClone->usings.empty() && importedClone->params.size() >= 2 &&
                  importedClone->params[1].type.isArray() &&
                  importedClone->params[1].type.arrayLength == 5 &&
                  !importedClone->params[1].type.arrayLengthExpr &&
                  !importedClone->params[1].type.arrayLengthHasConstParam,
              "imported constant resolves in clone interface using namespace");
        check(qualifiedClone && qualifiedClone->params.size() >= 2 &&
                  qualifiedClone->params[1].type.isArray() &&
                  qualifiedClone->params[1].type.arrayLength == 5 &&
                  !qualifiedClone->params[1].type.arrayLengthExpr,
              "qualified constant resolves inside deferred clone expression");
    }

    const std::string layoutSource = R"(
namespace ConstLayout;
public struct Pair16 { public i64 A; public i64 B; }
public struct Pair16Plain { public i64 A; public i64 B; }
public struct Triple24 { public i64 X; public i64 Y; public i64 Z; }
public struct Triple24Plain { public i64 X; public i64 Y; public i64 Z; }
public enum Payload { None, One(i64), Pair(i64, i64) }
public enum PayloadPlain { None, One(i64), Pair(i64, i64) }
public interface Ops { i32 F<const N: i32>(in [i32; N] a); }
impl Ops for Pair16 { i32 F<const N: i32>(in [i32; N] a) => N; }
impl Ops for Triple24 { i32 F<const N: i32>(in [i32; N] a) => N; }
impl Ops for Payload { i32 F<const N: i32>(in [i32; N] a) => N; }
public i32 Main() {
    [i32; 2] a = [1, 2];
    Pair16 pair = Pair16(1, 2);
    Triple24 tri = Triple24(1, 2, 3);
    Payload payload = Payload.One(4);
    return pair.F(a) + tri.F(a) + payload.F(a);
}
)";
    Diagnostics layoutDiags;
    Program layout = analyze(layoutSource, layoutDiags);
    check(!layoutDiags.hasErrors(), "const interface impl layout source analyzes cleanly");
    if (layoutDiags.hasErrors()) {
        printErrors(layoutDiags);
    } else {
        const StructDef* pair = structNamed(layout, "Pair16");
        const StructDef* pairPlain = structNamed(layout, "Pair16Plain");
        const StructDef* triple = structNamed(layout, "Triple24");
        const StructDef* triplePlain = structNamed(layout, "Triple24Plain");
        const EnumDef* payload = enumNamed(layout, "Payload");
        const EnumDef* payloadPlain = enumNamed(layout, "PayloadPlain");
        check(pair && pairPlain && triple && triplePlain && payload && payloadPlain,
              "const interface layout structs/enums present");
        if (pair && pairPlain && triple && triplePlain && payload && payloadPlain) {
            checkEq(pair->size, pairPlain->size, "const interface Pair16 size unchanged");
            checkEq(pair->align, pairPlain->align, "const interface Pair16 align unchanged");
            checkEq(triple->size, triplePlain->size, "const interface Triple24 size unchanged");
            checkEq(triple->align, triplePlain->align, "const interface Triple24 align unchanged");
            checkEq(static_cast<std::uint64_t>(payload->size),
                    static_cast<std::uint64_t>(payloadPlain->size),
                    "const interface payload enum size unchanged");
            checkEq(static_cast<std::uint64_t>(payload->align),
                    static_cast<std::uint64_t>(payloadPlain->align),
                    "const interface payload enum align unchanged");
            checkSysV(abi::classifySysV(*pair, layout), "const interface Pair16 SysV", 16, false,
                      {abi::SysVClass::Integer, abi::SysVClass::Integer}, 2, 0);
            checkSysV(abi::classifySysV(*triple, layout), "const interface Triple24 SysV", 24,
                      true, {}, 0, 0);
            checkSysV(abi::classifySysVAggregate(concreteEnumType(*payload), layout),
                      "const interface payload enum SysV", 24, true, {}, 0, 0);
            checkWindows(abi::classifyWindows(*pair, layout), "const interface Pair16 Windows",
                         16, false, true, true);
            checkWindows(abi::classifyWindows(*triple, layout), "const interface Triple24 Windows",
                         24, false, true, true);
            checkWindows(abi::classifyWindowsAggregate(concreteEnumType(*payload), layout),
                         "const interface payload enum Windows", 24, false, true, true);
        }
    }
}

void testInterfaceConstRegressions() {
    auto methodNamed = [](const InterfaceDef* def, std::string_view name) -> const Function* {
        if (!def) return nullptr;
        for (const auto& method : def->methods) {
            if (method && method->name == name) return method.get();
        }
        return nullptr;
    };
    const std::string source = R"(
namespace ConstRegress;
public const i32 K = 5;
public const i32 M = 3;
public struct Buf<const N: i32> {
    public [i32; N] Data;
    public i32 Len() => N;
}
public struct Holder<T> {
    public T Value;
    public [i32; K] A;
}
public enum Payload<T> {
    Empty,
    Data(T, [i32; M]),
}
public struct GlobalField {
    public [i32; K] Data;
}
public interface I {
    i32 ReadHolder<const K: i32>(Holder<i32> holder) => K + holder.Value + holder.A[4];
    i32 ReadPayload<const M: i32>(Payload<i32> p) => M + match (p) {
        Payload.Empty => 0,
        Payload.Data(v, a) => v + a[2],
    };
    i32 GlobalExpr<const N: i32>(in [i32; N + K] a) => N + a[0] + K;
    i32 ConstValue<const N: i32>() => N;
    i32 ParenBuf<const N: i32>(Buf<(N)> b) => N + b.Len();
    i32 ParenArray<const N: i32>(in [i32; (N)] a) => N + a[0];
    i32 ParenAlpha<const N: i32>(Buf<N> b);
    i32 ParenAlphaRev<const N: i32>(Buf<(N)> b);
}
public struct S { public i32 x; }
impl I for S {
    i32 ParenAlpha<const M: i32>(Buf<(M)> b) => M + b.Len();
    i32 ParenAlphaRev<const M: i32>(Buf<M> b) => M + b.Len();
}
public i32 Main() {
    const i32 K = 3;
    S s = S(0);
    [i32; 5] five = [1, 2, 3, 4, 5];
    [i32; 3] three = [1, 2, 3];
    [i32; 7] seven = [1, 2, 3, 4, 5, 6, 7];
    Holder<i32> holder = Holder::<i32>(7, five);
    Payload<i32> payload = Payload::<i32>.Data(9, three);
    GlobalField field = GlobalField(five);
    Buf<3> b3 = Buf::<3>(three);
    i32 a = s.ReadHolder::<2>(holder);
    i32 b = s.ReadPayload::<2>(payload);
    i32 c = s.GlobalExpr::<2>(seven);
    i32 d = s.ConstValue::<K>();
    i32 e = s.ParenBuf(b3) + s.ParenBuf::<3>(b3);
    i32 f = s.ParenArray(three) + s.ParenArray::<3>(three);
    i32 g = s.ParenAlpha(b3) + s.ParenAlpha::<3>(b3);
    i32 h = s.ParenAlphaRev(b3) + s.ParenAlphaRev::<3>(b3);
    return a + b + c + d + e + f + g + h + field.Data[4];
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "const interface shadowing/parenthesized regressions analyze cleanly");
    if (diags.hasErrors()) {
        printErrors(diags);
    } else {
        const StructDef* host = structNamed(program, "S");
        const StructDef* holder = concreteStruct(program, "Holder", {"i32"});
        const StructDef* globalField = structNamed(program, "GlobalField");
        const StructDef* buf3 = concreteStruct(program, "Buf", {"3"});
        const EnumDef* payload = nullptr;
        for (const auto& up : program.enums) {
            if (up && up->name == "Payload" && up->templateOrigin >= 0 &&
                up->typeArgs.size() == 1 && up->typeArgs[0] == Type::I32) {
                payload = up.get();
                break;
            }
        }
        check(host && holder && globalField && buf3 && payload,
              "const regression concrete instances present");
        check(holder && holder->fields.size() >= 2 &&
                  holder->fields[1].type.isArray() &&
                  holder->fields[1].type.arrayLength == 5 &&
                  !holder->fields[1].type.arrayLengthExpr &&
                  !holder->fields[1].type.arrayLengthHasConstParam,
              "Holder<i32> field resolves global K array length numerically");
        check(globalField && !globalField->fields.empty() &&
                  globalField->fields[0].type.isArray() &&
                  globalField->fields[0].type.arrayLength == 5 &&
                  !globalField->fields[0].type.arrayLengthExpr,
              "GlobalField resolves global K array length numerically");
        check(payload && payload->variants.size() >= 2 &&
                  payload->variants[1].payloadTypes.size() >= 2 &&
                  payload->variants[1].payloadTypes[1].isArray() &&
                  payload->variants[1].payloadTypes[1].arrayLength == 3 &&
                  !payload->variants[1].payloadTypes[1].arrayLengthExpr &&
                  !payload->variants[1].payloadTypes[1].arrayLengthHasConstParam,
              "Payload<i32> payload resolves global M array length numerically");
        const InterfaceDef* iface = interfaceNamed(program, "I");
        const Function* readHolderTmpl = methodNamed(iface, "ReadHolder");
        const Function* readPayloadTmpl = methodNamed(iface, "ReadPayload");
        const Function* globalExprTmpl = methodNamed(iface, "GlobalExpr");
        const Function* parenBufTmpl = methodNamed(iface, "ParenBuf");
        const Function* parenArrayTmpl = methodNamed(iface, "ParenArray");
        check(readHolderTmpl && readHolderTmpl->params.size() >= 2 && holder &&
                  readHolderTmpl->params[1].type.structId == holder->id,
              "ReadHolder<i32> signature instantiates concrete Holder<i32>");
        check(readPayloadTmpl && readPayloadTmpl->params.size() >= 2 && payload &&
                  readPayloadTmpl->params[1].type.enumId == payload->id,
              "ReadPayload<i32> signature instantiates concrete Payload<i32>");
        check(globalExprTmpl && globalExprTmpl->params.size() >= 2 &&
                  globalExprTmpl->params[1].type.isArray() &&
                  globalExprTmpl->params[1].type.arrayLengthHasConstParam &&
                  globalExprTmpl->params[1].type.arrayLengthExpr,
              "GlobalExpr symbolic signature preserves N + K expression");
        check(parenBufTmpl && parenBufTmpl->params.size() >= 2 &&
                  parenBufTmpl->params[1].type.typeArgs.size() == 1 &&
                  parenBufTmpl->params[1].type.typeArgs[0].isConstParam() &&
                  parenBufTmpl->params[1].type.typeArgs[0].name == "N",
              "parenthesized direct const argument normalizes to ConstParam");
        check(parenArrayTmpl && parenArrayTmpl->params.size() >= 2 &&
                  parenArrayTmpl->params[1].type.isArray() &&
                  parenArrayTmpl->params[1].type.arrayLengthHasConstParam &&
                  parenArrayTmpl->params[1].type.arrayLengthExpr,
              "parenthesized array length stays deferred symbolic");
        if (host) {
            const Type hostType = concreteStructType(*host);
            const Function* readHolderClone =
                findImplMethod(program, "ConstRegress.I", "S", "ReadHolder",
                               MethodKind::SynthesizedDefault);
            const Function* globalExprClone =
                findImplMethod(program, "ConstRegress.I", "S", "GlobalExpr",
                               MethodKind::SynthesizedDefault);
            const Function* parenBufClone =
                findImplMethod(program, "ConstRegress.I", "S", "ParenBuf",
                               MethodKind::SynthesizedDefault);
            const Function* parenArrayClone =
                findImplMethod(program, "ConstRegress.I", "S", "ParenArray",
                               MethodKind::SynthesizedDefault);
            const Function* parenAlphaClone =
                findImplMethod(program, "ConstRegress.I", "S", "ParenAlpha",
                               MethodKind::InterfaceImpl);
            const Function* parenAlphaRevClone =
                findImplMethod(program, "ConstRegress.I", "S", "ParenAlphaRev",
                               MethodKind::InterfaceImpl);
            check(readHolderClone && holder && readHolderClone->params.size() >= 2 &&
                      readHolderClone->params[1].type.structId == holder->id,
                  "ReadHolder default clone keeps concrete Holder<i32> signature");
            check(globalExprClone && globalExprClone->params.size() >= 2 &&
                      globalExprClone->params[1].type.isArray() &&
                      globalExprClone->params[1].type.arrayLength == 7 &&
                      !globalExprClone->params[1].type.arrayLengthExpr &&
                      !globalExprClone->params[1].type.arrayLengthHasConstParam,
                  "GlobalExpr clone resolves N + global K to numeric length 7");
            check(parenBufClone && buf3 && parenBufClone->params.size() >= 2 &&
                      parenBufClone->params[1].type.structId == buf3->id &&
                      parenBufClone->linkName() ==
                          interfaceImplLinkName(hostType, "ConstRegress.I", "ParenBuf",
                                                {Type::constInt(3)}, program),
                  "ParenBuf inferred/explicit clone uses concrete Buf<3> and K link");
            check(parenArrayClone && parenArrayClone->params.size() >= 2 &&
                      parenArrayClone->params[1].type.isArray() &&
                      parenArrayClone->params[1].type.arrayLength == 3 &&
                      !parenArrayClone->params[1].type.arrayLengthExpr,
                  "ParenArray clone resolves parenthesized N to numeric length 3");
            check(parenAlphaClone && parenAlphaRevClone && buf3 &&
                      parenAlphaClone->params.size() >= 2 &&
                      parenAlphaRevClone->params.size() >= 2 &&
                      parenAlphaClone->params[1].type.structId == buf3->id &&
                      parenAlphaRevClone->params[1].type.structId == buf3->id &&
                      parenAlphaClone->linkName() ==
                          interfaceImplLinkName(hostType, "ConstRegress.I", "ParenAlpha",
                                                {Type::constInt(3)}, program) &&
                      parenAlphaRevClone->linkName() ==
                          interfaceImplLinkName(hostType, "ConstRegress.I", "ParenAlphaRev",
                                                {Type::constInt(3)}, program),
                  "parenthesized direct const override contracts match and link K3");
            const std::string constLink3 = interfaceImplLinkName(
                hostType, "ConstRegress.I", "ConstValue", {Type::constInt(3)}, program);
            const std::string constLink5 = interfaceImplLinkName(
                hostType, "ConstRegress.I", "ConstValue", {Type::constInt(5)}, program);
            check(hasLinkName(program, constLink3) && !hasLinkName(program, constLink5),
                  "local i32 constant K call binds local 3 not global 5");
        }
    }

    expectClean("parenthesized direct const params match alpha renaming",
                "namespace Ok; public struct Buf<const N: i32> { public [i32; N] D; } "
                "public interface I { i32 F<const N: i32>(Buf<(N)> b) => N; } "
                "public struct S { public i32 x; } impl I for S {} "
                "public i32 Main() { S s = S(0); [i32; 3] a = [1, 2, 3]; "
                "Buf<3> b = Buf::<3>(a); return s.F(b) + s.F::<3>(b); }");
    expectCode("parenthesized direct const contract mismatch remains E0229",
               "namespace Bad; public struct Buf<const N: i32> { public [i32; N] D; } "
               "public interface I { i32 F<const N: i32>(Buf<N> b); } "
               "public struct S { public i32 x; } "
               "impl I for S { i32 F<const M: i32>(Buf<(M + 1)> b) => M; } "
               "public i32 Main() => 0;",
               "E0229");
    expectCode("local non-i32 constant shadows global i32 raw argument",
               "namespace Bad; public const i32 K = 5; "
               "public interface I { i32 F<const N: i32>() => N; } "
               "public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(0); const str K = \"x\"; return s.F::<K>(); }",
               "E0901");
    expectCode("local nonconstant i32 shadow rejects raw const argument",
               "namespace Bad; public const i32 K = 5; "
               "public interface I { i32 F<const N: i32>() => N; } "
               "public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(0); i32 K = 2; return s.F::<K>(); }",
               "E0901");
    expectCode("parameter nonconstant i32 shadow rejects raw const argument",
               "namespace Bad; public const i32 K = 5; "
               "public interface I { i32 F<const N: i32>() => N; } "
               "public struct S { public i32 x; } impl I for S {} "
               "public i32 Use(S s, i32 K) => s.F::<K>(); "
               "public i32 Main() { S s = S(0); return Use(s, 2); }",
               "E0901");
    {
        const std::string lexicalSource = R"(
namespace Lexical;
public const i32 K = 5;
public interface I { i32 F<const N: i32>() => N; }
public struct S { public i32 x; }
impl I for S {}
public i32 UnderShadow(S s) {
    i32 K = 2;
    {
        const i32 L = 4;
        return s.F::<Lexical.K>() + s.F::<L>() + K;
    }
}
public i32 Main() {
    S s = S(0);
    return UnderShadow(s);
}
)";
        Diagnostics lexDiags;
        Program lex = analyze(lexicalSource, lexDiags);
        check(!lexDiags.hasErrors(),
              "qualified global and nested local const resolve under nonconstant shadow");
        if (lexDiags.hasErrors()) {
            printErrors(lexDiags);
        } else {
            const StructDef* host = structNamed(lex, "S");
            check(host != nullptr, "lexical shadow host present");
            if (host) {
                const Type hostType = concreteStructType(*host);
                const std::string globalLink = interfaceImplLinkName(
                    hostType, "Lexical.I", "F", {Type::constInt(5)}, lex);
                const std::string localLink = interfaceImplLinkName(
                    hostType, "Lexical.I", "F", {Type::constInt(4)}, lex);
                const std::string badLink = interfaceImplLinkName(
                    hostType, "Lexical.I", "F", {Type::constInt(2)}, lex);
                check(hasLinkName(lex, globalLink) && hasLinkName(lex, localLink) &&
                          !hasLinkName(lex, badLink),
                      "lexical fallback uses global K=5 and local const L=4 not local K=2");
            }
        }
    }
}

} // namespace

void testGenericDelegateContracts() {
    const std::string source = R"(
namespace IGD;
public delegate R Transform<T, R>(T value);
public delegate R Other<T, R>(T value);
public interface Invoker {
    i32 Apply<A>(Transform<A, i32> f, A value);
    str Text<A>(Transform<A, str> f, A value);
    i32 Fixed(Transform<i32, i32> f, i32 value);
    i32 Boost<A>(Transform<A, i32> f, A value) => this.Apply::<A>(f, value) + 1;
}
public interface Mapper {
    i32 Map<A>(Transform<A, i32> f, A value) => f(value);
}
public struct Host { public i32 Base; }
impl Invoker for Host {
    i32 Apply<B>(Transform<B, i32> f, B value) => f(value) + this.Base;
    str Text<B>(Transform<B, str> f, B value) => f(value);
    i32 Fixed(Transform<i32, i32> f, i32 value) => f(value) + this.Base;
}
public struct FixedHost { public i32 Base; }
impl Mapper for FixedHost {
    i32 Map(Transform<i32, i32> f, i32 value) => f(value) + this.Base;
}
private i32 Inc(i32 x) => x + 1;
private str Render(i32 x) => x > 0 ? "pos" : "neg";
public i32 Main() {
    Host h = Host(1);
    FixedHost f = FixedHost(1);
    Transform<i32, i32> inc = Inc;
    if (h.Apply::<i32>(Inc, 40) != 42) { return 1; }
    if (h.Text::<i32>(Render, 41) != "pos") { return 2; }
    if (h.Boost::<i32>(Inc, 40) != 43) { return 3; }
    if (h.Fixed(Inc, 40) != 42) { return 4; }
    if (f.Map(Inc, 40) != 42) { return 5; }
    if (f.Map((i32 x) => x + 1, 40) != 42) { return 6; }
    if (f.Map(inc, 40) != 42) { return 7; }
    if (f.Map::<i32>(Inc, 40) != 42) { return 8; }
    if (Mapper.Map(f, Inc, 40) != 42) { return 9; }
    if (Mapper.Map(f, (i32 x) => x + 1, 40) != 42) { return 10; }
    return 0;
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "generic delegate interface source should analyze cleanly");
    if (diags.hasErrors()) {
        printErrors(diags);
        return;
    }
    auto methodNamed = [](const InterfaceDef* def,
                          std::string_view name) -> const Function* {
        if (!def) return nullptr;
        for (const auto& method : def->methods) {
            if (method && method->name == name) return method.get();
        }
        return nullptr;
    };
    const InterfaceDef* invoker = interfaceNamed(program, "Invoker");
    const Function* applyIface = methodNamed(invoker, "Apply");
    check(applyIface != nullptr, "generic delegate interface method retained");
    if (applyIface) {
        check(applyIface->params.size() == 3 && applyIface->typeParams.size() == 1 &&
                  applyIface->params[1].type.kind == Type::Kind::Delegate &&
                  applyIface->params[1].type.delegateId < 0 &&
                  applyIface->params[1].type.name == "IGD.Transform" &&
                  applyIface->params[1].type.typeArgs.size() == 2 &&
                  applyIface->params[1].type.typeArgs[0].isTypeParam() &&
                  applyIface->params[1].type.typeArgs[0].name == "A" &&
                  applyIface->params[1].type.typeArgs[1] == Type::I32 &&
                  applyIface->params[2].type.isTypeParam() &&
                  applyIface->params[2].type.name == "A",
              "interface method stores symbolic generic delegate placeholder");
    }
    const Function* applyClone =
        findImplMethod(program, "IGD.Invoker", "Host", "Apply", MethodKind::InterfaceImpl);
    const Function* textClone =
        findImplMethod(program, "IGD.Invoker", "Host", "Text", MethodKind::InterfaceImpl);
    const Function* boostClone =
        findImplMethod(program, "IGD.Invoker", "Host", "Boost", MethodKind::SynthesizedDefault);
    const Function* fixedClone =
        findImplMethod(program, "IGD.Invoker", "Host", "Fixed", MethodKind::InterfaceImpl);
    const Function* mapOverride =
        findImplMethod(program, "IGD.Mapper", "FixedHost", "Map", MethodKind::InterfaceImpl);
    check(applyClone && textClone && boostClone && fixedClone && mapOverride,
          "alpha-renamed generic delegate interface clones and override present");
    if (applyClone) {
        check(applyClone->methodTypeArgs.size() == 1 &&
                  applyClone->methodTypeArgs[0] == Type::I32 &&
                  applyClone->params.size() == 3 &&
                  applyClone->params[1].type.kind == Type::Kind::Delegate &&
                  applyClone->params[1].type.delegateId >= 0 &&
                  applyClone->params[1].type.typeArgs.size() == 2 &&
                  applyClone->params[1].type.typeArgs[0] == Type::I32 &&
                  applyClone->params[1].type.typeArgs[1] == Type::I32 &&
                  typeName(applyClone->params[1].type) == "Transform<i32, i32>" &&
                  applyClone->params[2].type == Type::I32 &&
                  applyClone->returnType == Type::I32,
              "generic impl clone substitutes concrete generic delegate signature");
    }
    if (textClone) {
        check(textClone->params.size() == 3 &&
                  textClone->params[1].type.kind == Type::Kind::Delegate &&
                  textClone->params[1].type.typeArgs.size() == 2 &&
                  textClone->params[1].type.typeArgs[0] == Type::I32 &&
                  textClone->params[1].type.typeArgs[1] == Type::Str &&
                  textClone->returnType == Type::Str,
              "generic impl Text clone keeps concrete generic delegate parameter");
    }
    if (boostClone) {
        check(boostClone->params.size() == 3 &&
                  boostClone->params[1].type.kind == Type::Kind::Delegate &&
                  boostClone->params[1].type.typeArgs.size() == 2 &&
                  boostClone->params[1].type.typeArgs[0] == Type::I32 &&
                  boostClone->params[1].type.typeArgs[1] == Type::I32,
              "interface default clone substitutes generic delegate parameter");
    }
    if (fixedClone) {
        check(fixedClone->params.size() == 3 &&
                  fixedClone->params[1].type.kind == Type::Kind::Delegate &&
                  fixedClone->params[1].type.typeArgs.size() == 2 &&
                  fixedClone->params[1].type.typeArgs[0] == Type::I32 &&
                  fixedClone->params[1].type.typeArgs[1] == Type::I32,
              "concrete generic delegate parameter in interface impl");
    }
    if (mapOverride) {
        check(mapOverride->params.size() == 3 &&
                  mapOverride->params[1].type.kind == Type::Kind::Delegate &&
                  mapOverride->params[1].type.delegateId >= 0 &&
                  mapOverride->params[1].type.typeArgs.size() == 2 &&
                  mapOverride->params[1].type.typeArgs[0] == Type::I32 &&
                  mapOverride->params[1].type.typeArgs[1] == Type::I32,
              "non-generic override maps own param through delegate placeholder");
        check(findImplMethod(program, "IGD.Mapper", "FixedHost", "Map",
                             MethodKind::SynthesizedDefault) == nullptr,
              "non-generic override suppresses generic default synthesis");
    }

    expectClean("alpha-renamed generic delegate impl contract", R"(
namespace Alpha;
public delegate R Transform<T, R>(T value);
public interface I { i32 Apply<A>(Transform<A, i32> f, A value); }
public struct S { public i32 X; }
impl I for S { i32 Apply<B>(Transform<B, i32> f, B value) => f(value) + this.X; }
private i32 Inc(i32 x) => x + 1;
public i32 Main() { S s = S(1); return s.Apply::<i32>(Inc, 40); }
)");
    expectCode("generic delegate interface contract template mismatch reports E0229", R"(
namespace Alpha;
public delegate R Transform<T, R>(T value);
public delegate R Other<T, R>(T value);
public interface I { i32 Apply<A>(Transform<A, i32> f, A value); }
public struct S { public i32 X; }
impl I for S { i32 Apply<B>(Other<B, i32> f, B value) => 0; }
public i32 Main() => 0;
)", "E0229");
    expectCode("generic delegate interface contract argument mismatch reports E0229", R"(
namespace Alpha;
public delegate R Transform<T, R>(T value);
public interface I { i32 Apply<A>(Transform<A, i32> f, A value); }
public struct S { public i32 X; }
impl I for S { i32 Apply<B>(Transform<B, i64> f, B value) => 0; }
public i32 Main() => 0;
)", "E0229");
    expectClean("non-generic override maps through delegate template placeholder", R"(
namespace Alpha;
public delegate R Transform<T, R>(T value);
public interface I { i32 Run<A>(Transform<A, i32> f, A value) => f(value); }
public struct S { public i32 X; }
impl I for S { i32 Run(Transform<i32, i32> f, i32 value) => f(value) + this.X; }
private i32 Inc(i32 x) => x + 1;
public i32 Main() {
    S s = S(1);
    Transform<i32, i32> inc = Inc;
    return s.Run(Inc, 40) + s.Run((i32 x) => x + 1, 40) + s.Run(inc, 40) +
           s.Run::<i32>(Inc, 40);
}
)");
    expectCode("non-generic delegate override mismatched bare callback reports E0701", R"(
namespace Alpha;
public delegate R Transform<T, R>(T value);
public interface I { i32 Map<A>(Transform<A, i32> f, A value) => f(value); }
public struct S { public i32 X; }
impl I for S { i32 Map(Transform<i32, i32> f, i32 value) => f(value) + this.X; }
private i32 Bad(i64 x) => 1;
public i32 Main() {
    S s = S(1);
    return s.Map(Bad, 40);
}
)", "E0701");
    expectCode("non-generic delegate override template mismatch reports E0229", R"(
namespace Alpha;
public delegate R Transform<T, R>(T value);
public delegate R Other<T, R>(T value);
public interface I { i32 Run<A>(Transform<A, i32> f, A value) => f(value); }
public struct S { public i32 X; }
impl I for S { i32 Run(Other<i32, i32> f, i32 value) => 0; }
public i32 Main() => 0;
)", "E0229");
    expectCode("non-generic delegate override concrete arg mismatch reports E0229", R"(
namespace Alpha;
public delegate R Transform<T, R>(T value);
public interface I { i32 Run<A>(Transform<A, i32> f, A value) => f(value); }
public struct S { public i32 X; }
impl I for S { i32 Run(Transform<i32, i64> f, i32 value) => 0; }
public i32 Main() => 0;
)", "E0229");
    expectCode("non-generic delegate override single own param conflict reports E0229", R"(
namespace Alpha;
public delegate R Transform<T, R>(T value);
public interface I { i32 Run<A>(Transform<A, i32> f, A value) => f(value); }
public struct S { public i32 X; }
impl I for S { i32 Run(Transform<i32, i32> f, str value) => 0; }
public i32 Main() => 0;
)", "E0229");
}

int main() {
    testParserMetadataAndBounds();
    testNamesMapsAndCollisions();
    testSupertraitsAndBounds();
    testImplContractsDefaultsAndCoherence();
    testConcreteResolutionAndReceivers();
    testBoundedGenericsAndProvenance();
    testDiagnosticsAndRetirement();
    testLinkNamesReachabilityAndAbi();
    testGenericInterfaceMethods();
    testInterfaceConstMethods();
    testInterfaceConstRegressions();
    testGenericDelegateContracts();
    if (failures != 0) {
        std::cerr << failures << " interface unit check(s) failed\n";
        return 1;
    }
    return 0;
}
