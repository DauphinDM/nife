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

Program parseOnly(const std::string& source, Diagnostics& diags) {
    Lexer lexer(source, diags);
    auto tokens = lexer.lex();
    Parser parser(std::move(tokens), diags);
    return parser.parse();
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

int countCode(const Diagnostics& diags, std::string_view code) {
    int count = 0;
    for (const auto& d : diags.items()) {
        if (d.code == code) ++count;
    }
    return count;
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
    if (diags.hasErrors()) printErrors(diags);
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
    if (diags.hasErrors()) printErrors(diags);
}

void expectFileCode(const std::string& label, std::initializer_list<std::string_view> files,
                    std::string_view code) {
    Diagnostics diags;
    analyzeFiles(files, diags);
    check(hasCode(diags, code), label + " should report " + std::string(code));
}

bool argsMatch(const std::vector<Type>& types, std::initializer_list<std::string_view> names) {
    if (types.size() != names.size()) return false;
    std::size_t i = 0;
    for (const std::string_view name : names) {
        if (typeName(types[i]) != name) return false;
        ++i;
    }
    return true;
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

const StructDef* concreteStruct(const Program& program, std::string_view name,
                                std::initializer_list<std::string_view> args) {
    for (const auto& up : program.structs) {
        if (!up || up->name != name || up->templateOrigin < 0) continue;
        if (argsMatch(up->typeArgs, args)) return up.get();
    }
    return nullptr;
}

const EnumDef* concreteEnum(const Program& program, std::string_view name,
                            std::initializer_list<std::string_view> args) {
    for (const auto& up : program.enums) {
        if (!up || up->name != name || up->templateOrigin < 0) continue;
        if (argsMatch(up->typeArgs, args)) return up.get();
    }
    return nullptr;
}

const Function* methodTemplate(const StructDef* tmpl, std::string_view name) {
    if (!tmpl) return nullptr;
    for (const auto& method : tmpl->methods) {
        if (method && method->name == name) return method.get();
    }
    return nullptr;
}

const Function* methodTemplate(const EnumDef* tmpl, std::string_view name) {
    if (!tmpl) return nullptr;
    for (const auto& method : tmpl->methods) {
        if (method && method->name == name) return method.get();
    }
    return nullptr;
}

const Function* methodClone(const Program& program, int ownerId, std::string_view name,
                            std::initializer_list<std::string_view> methodArgs = {}) {
    for (const auto& up : program.functions) {
        if (up && up->isMethod && up->ownerId == ownerId && up->name == name &&
            argsMatch(up->methodTypeArgs, methodArgs)) {
            return up.get();
        }
    }
    return nullptr;
}

int countMethodClones(const Program& program, int ownerId, std::string_view name,
                      std::initializer_list<std::string_view> methodArgs = {}) {
    int count = 0;
    for (const auto& up : program.functions) {
        if (up && up->isMethod && up->ownerId == ownerId && up->name == name &&
            argsMatch(up->methodTypeArgs, methodArgs)) {
            ++count;
        }
    }
    return count;
}

const Function* functionByLinkName(const Program& program, std::string_view linkName) {
    for (const auto& up : program.functions) {
        if (up && up->linkName() == linkName) return up.get();
    }
    return nullptr;
}

const Function* findFree(const Program& program, std::string_view name) {
    for (const auto& up : program.functions) {
        if (up && !up->isMethod && up->name == name) return up.get();
    }
    return nullptr;
}

int functionIndex(const Program& program, const Function* target) {
    for (std::size_t i = 0; i < program.functions.size(); ++i) {
        if (program.functions[i].get() == target) return static_cast<int>(i);
    }
    return -1;
}

void collectCallsExpr(const Expr& expr, std::vector<const Expr*>& out) {
    if (expr.kind == Expr::Kind::Call || expr.kind == Expr::Kind::MethodCall) out.push_back(&expr);
    if (expr.a) collectCallsExpr(*expr.a, out);
    if (expr.b) collectCallsExpr(*expr.b, out);
    if (expr.c) collectCallsExpr(*expr.c, out);
    for (const auto& arg : expr.args) {
        if (arg) collectCallsExpr(*arg, out);
    }
    for (const auto& arm : expr.matchArms) {
        if (arm.guard) collectCallsExpr(*arm.guard, out);
        if (arm.body) collectCallsExpr(*arm.body, out);
    }
}

void collectCallsStmt(const Stmt& stmt, std::vector<const Expr*>& out) {
    if (stmt.expr) collectCallsExpr(*stmt.expr, out);
    for (const auto& child : stmt.stmts) {
        if (child) collectCallsStmt(*child, out);
    }
    if (stmt.thenBranch) collectCallsStmt(*stmt.thenBranch, out);
    if (stmt.elseBranch) collectCallsStmt(*stmt.elseBranch, out);
    for (const auto& arm : stmt.arms) {
        if (arm.guard) collectCallsExpr(*arm.guard, out);
        if (arm.body) collectCallsStmt(*arm.body, out);
    }
}

std::vector<const Expr*> callsInFunction(const Function* fn) {
    std::vector<const Expr*> out;
    if (fn && fn->body) collectCallsStmt(*fn->body, out);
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

const Stmt* findDeclStmt(const Stmt& stmt, std::string_view name) {
    if (stmt.kind == Stmt::Kind::VarDecl && stmt.name == name) return &stmt;
    for (const auto& child : stmt.stmts) {
        if (!child) continue;
        if (const Stmt* found = findDeclStmt(*child, name)) return found;
    }
    if (stmt.thenBranch) {
        if (const Stmt* found = findDeclStmt(*stmt.thenBranch, name)) return found;
    }
    if (stmt.elseBranch) {
        if (const Stmt* found = findDeclStmt(*stmt.elseBranch, name)) return found;
    }
    for (const auto& arm : stmt.arms) {
        if (arm.body) {
            if (const Stmt* found = findDeclStmt(*arm.body, name)) return found;
        }
    }
    return nullptr;
}

const Expr* returnedExpr(const Function* fn) {
    if (!fn || !fn->body) return nullptr;
    for (const auto& stmt : fn->body->stmts) {
        if (stmt && stmt->kind == Stmt::Kind::Return && stmt->expr) return stmt->expr.get();
    }
    return nullptr;
}

const Expr* findExprKindInExpr(const Expr& expr, Expr::Kind kind) {
    if (expr.kind == kind) return &expr;
    if (expr.a) {
        if (const Expr* found = findExprKindInExpr(*expr.a, kind)) return found;
    }
    if (expr.b) {
        if (const Expr* found = findExprKindInExpr(*expr.b, kind)) return found;
    }
    if (expr.c) {
        if (const Expr* found = findExprKindInExpr(*expr.c, kind)) return found;
    }
    for (const auto& arg : expr.args) {
        if (!arg) continue;
        if (const Expr* found = findExprKindInExpr(*arg, kind)) return found;
    }
    for (const auto& arm : expr.matchArms) {
        if (arm.guard) {
            if (const Expr* found = findExprKindInExpr(*arm.guard, kind)) return found;
        }
        if (arm.body) {
            if (const Expr* found = findExprKindInExpr(*arm.body, kind)) return found;
        }
    }
    return nullptr;
}

const Expr* findConstructInStmt(const Stmt& stmt, std::string_view name) {
    if (stmt.expr) {
        if (const Expr* found = findExprKindInExpr(*stmt.expr, Expr::Kind::Construct)) {
            if (found->name == name) return found;
        }
        if (const Expr* found = findExprKindInExpr(*stmt.expr, Expr::Kind::EnumConstruct)) {
            if (found->name == name) return found;
        }
    }
    for (const auto& child : stmt.stmts) {
        if (!child) continue;
        if (const Expr* found = findConstructInStmt(*child, name)) return found;
    }
    if (stmt.thenBranch) {
        if (const Expr* found = findConstructInStmt(*stmt.thenBranch, name)) return found;
    }
    if (stmt.elseBranch) {
        if (const Expr* found = findConstructInStmt(*stmt.elseBranch, name)) return found;
    }
    for (const auto& arm : stmt.arms) {
        if (arm.body) {
            if (const Expr* found = findConstructInStmt(*arm.body, name)) return found;
        }
    }
    return nullptr;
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
    for (const abi::SysVClass expected : chunks) {
        if (index < actual.chunks.size() && actual.chunks[index] != expected) {
            check(false, label + " chunk " + std::to_string(index));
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

void testParserRetainsOwnParametersAndBounds() {
    const std::string source = R"(
namespace Parse;
using std;
public interface Named { i32 Score(); }
public interface Ranked : Named { i32 Rank(); }
public struct Pair<A, B> { public A First; public B Second; }
public struct Player {
    public i32 Score;
    public U Describe<U: Named + Ranked>(U value, str prefix) => prefix;
    public mut void Bump<A, B>(A a, B b) {}
}
public struct Box<T> {
    public T Value;
    public U Convert<U: Ranked>(U seed, T next) => seed;
    public Pair<T, U> Zip<U>(U other) => Pair::<T, U>(Value, other);
}
public enum Color {
    Red, Blue,
    public str Label<U: Named>(U value) => "x";
}
public enum Option<T> {
    None, Some(T),
    public U Map<U: Ranked>(U seed) => seed;
}
)";
    Diagnostics diags;
    Program program = parseOnly(source, diags);
    check(!diags.hasErrors(), "generic method declarations parse cleanly");
    if (diags.hasErrors()) {
        printErrors(diags);
        return;
    }
    checkEq(program.structTemplates.size(), 2, "two generic struct templates parsed");
    checkEq(program.enumTemplates.size(), 1, "one generic enum template parsed");
    checkEq(program.enums.size(), 1, "one concrete enum parsed");
    checkEq(program.functions.size(), 3, "concrete owner methods collected as functions");
    const StructDef* player = nullptr;
    for (const auto& up : program.structs) {
        if (up && up->name == "Player") player = up.get();
    }
    check(player != nullptr && player->fields.size() == 1,
          "Player concrete struct retains fields only");
    const Function* describe = nullptr;
    const Function* bump = nullptr;
    const Function* label = nullptr;
    for (const auto& fn : program.functions) {
        if (!fn) continue;
        if (fn->ownerName == "Player" && fn->name == "Describe") describe = fn.get();
        if (fn->ownerName == "Player" && fn->name == "Bump") bump = fn.get();
        if (fn->ownerName == "Color" && fn->name == "Label") label = fn.get();
    }
    check(describe && bump && label, "concrete struct/enum own-parameter methods parsed");
    if (describe) {
        check(describe->isMethod && !describe->ownerIsEnum && !describe->mutatesReceiver,
              "Describe method metadata");
        check(describe->ownerName == "Player" && describe->namespaceName == "Parse",
              "Describe owner metadata");
        checkEq(describe->typeParams.size(), 1, "Describe own type parameter count");
        if (describe->typeParams.size() == 1) {
            const TypeParam& param = describe->typeParams[0];
            check(param.name == "U", "Describe own parameter U");
            checkEq(param.bounds.size(), 2, "Describe own bound count");
            if (param.bounds.size() == 2) {
                check(param.bounds[0].rawName == "Named" && param.bounds[1].rawName == "Ranked",
                      "Describe bounds retain raw names");
                check(param.bounds[0].type.name == "Named" &&
                          param.bounds[1].type.name == "Ranked",
                      "Describe bounds retain parsed types");
            }
        }
        check(describe->returnType == Type::typeParam("U"), "Describe return type U");
        checkEq(describe->params.size(), 3, "Describe receiver, own value and prefix params");
        if (describe->params.size() == 3) {
            check(describe->params[0].name == "this" && describe->params[0].mode == Mode::In,
                  "Describe hidden receiver mode In");
            check(describe->params[0].type.kind == Type::Kind::Struct &&
                      describe->params[0].type.name == "Player" &&
                      describe->params[0].type.typeArgs.empty() &&
                      describe->params[0].type.isTypeParam() == false,
                  "Describe receiver is concrete owner without own parameters");
            check(describe->params[1].name == "value" &&
                      describe->params[1].type == Type::typeParam("U"),
                  "Describe value parameter U");
            check(describe->params[2].name == "prefix" && describe->params[2].type == Type::Str,
                  "Describe prefix parameter str");
        }
    }
    if (bump) {
        check(bump->mutatesReceiver, "Bump mutates receiver");
        checkEq(bump->typeParams.size(), 2, "Bump independent own parameters");
        if (bump->params.size() == 3) {
            check(bump->params[0].mode == Mode::Ref, "Bump hidden receiver Ref");
            check(bump->params[1].type == Type::typeParam("A") &&
                      bump->params[2].type == Type::typeParam("B"),
                  "Bump ordered own params");
        }
    }
    if (label) {
        check(label->ownerIsEnum && label->ownerName == "Color", "Label enum method metadata");
        check(label->typeParams.size() == 1 &&
                  !label->typeParams[0].bounds.empty() &&
                  label->typeParams[0].bounds[0].rawName == "Named",
              "Label own bound Named retained");
        if (label->params.size() == 2) {
            check(label->params[0].type.kind == Type::Kind::Enum ||
                      label->params[0].type.kind == Type::Kind::PayloadEnum,
                  "Label receiver is enum owner");
            check(!label->params[0].type.isTypeParam(),
                  "Label receiver excludes own type parameter");
        }
    }

    const StructDef* box = templateStruct(program, "Box");
    const StructDef* pair = templateStruct(program, "Pair");
    const EnumDef* color = nullptr;
    for (const auto& up : program.enums) {
        if (up && up->name == "Color") color = up.get();
    }
    const EnumDef* option = templateEnum(program, "Option");
    const Function* convert = methodTemplate(box, "Convert");
    const Function* zip = methodTemplate(box, "Zip");
    const Function* map = methodTemplate(option, "Map");
    check(box && pair && color && option && convert && zip && map,
          "generic owner templates and own-parameter methods retained");
    if (box && convert && zip) {
        checkEq(box->methods.size(), 2, "Box template method count");
        check(convert->ownerName == "Box" && convert->isMethod, "Convert template metadata");
        check(convert->mutatesReceiver == false, "Convert receiver readonly");
        check(convert->typeParams.size() == 1 && convert->typeParams[0].name == "U" &&
                  convert->typeParams[0].bounds.size() == 1 &&
                  convert->typeParams[0].bounds[0].rawName == "Ranked",
              "Convert own parameter and bound retained");
        check(convert->returnType == Type::typeParam("U"), "Convert return U");
        checkEq(convert->params.size(), 3, "Convert receiver, seed, next params");
        if (convert->params.size() == 3) {
            const Param& receiver = convert->params[0];
            check(receiver.type.kind == Type::Kind::Struct &&
                      receiver.type.name == "Box" &&
                      argsMatch(receiver.type.typeArgs, {"T"}) &&
                      receiver.type.typeArgs[0].isTypeParam() &&
                      receiver.type.typeArgs[0].name == "T",
                  "Convert receiver uses owner T only");
            check(convert->params[1].type == Type::typeParam("U") &&
                      convert->params[2].type == Type::typeParam("T"),
                  "Convert seed U and next owner T");
        }
        check(zip->returnType.kind == Type::Kind::Struct &&
                  zip->returnType.name == "Pair" &&
                  argsMatch(zip->returnType.typeArgs, {"T", "U"}),
              "Zip return Pair<T, U> retains both scopes");
        checkEq(zip->params.size(), 2, "Zip receiver and other params");
        if (zip->params.size() == 2) {
            check(zip->params[0].type.kind == Type::Kind::Struct &&
                      zip->params[0].type.name == "Box" &&
                      argsMatch(zip->params[0].type.typeArgs, {"T"}) &&
                      zip->params[0].type.typeArgs[0].isTypeParam(),
                  "Zip receiver excludes U");
            check(zip->params[1].type == Type::typeParam("U"), "Zip other U");
        }
    }
    if (option && map) {
        check(map->ownerIsEnum && map->ownerName == "Option", "Map enum template metadata");
        check(map->typeParams.size() == 1 && map->typeParams[0].name == "U" &&
                  map->typeParams[0].bounds.size() == 1 &&
                  map->typeParams[0].bounds[0].rawName == "Ranked",
              "Map own bound retained");
        check(map->params.size() == 2 &&
                  map->params[0].type.kind == Type::Kind::PayloadEnum &&
                  map->params[0].type.name == "Option" &&
                  argsMatch(map->params[0].type.typeArgs, {"T"}),
              "Map receiver uses owner T only");
    }

    Diagnostics recoveredDiags;
    Program recovered = parseOnly(R"(
namespace Recover;
public struct S {
    public i32 X;
    public U Broken<U V>(U x) => x;
    public i32 After<U>(U x) => X;
}
public i32 Main() => 0;
)", recoveredDiags);
    check(hasCode(recoveredDiags, "E0501"), "malformed own parameter list reports E0501");
    const StructDef* s = nullptr;
    for (const auto& up : recovered.structs) {
        if (up && up->name == "S") s = up.get();
    }
    const Function* after = nullptr;
    for (const auto& fn : recovered.functions) {
        if (fn && fn->ownerName == "S" && fn->name == "After") after = fn.get();
    }
    check(s && after, "parser recovers malformed own parameter list through next method");
    check(findFree(recovered, "Main") != nullptr, "parser recovery keeps following Main");

    Diagnostics emptyDiags;
    parseOnly("namespace Empty; public struct S { public i32 X; public i32 Bad<>(i32 x) => x; }",
              emptyDiags);
    check(hasCode(emptyDiags, "E0501"), "empty own parameter list parses with E0501");
}

void testValidationAndScopeDiagnostics() {
    expectClean("valid own parameters and bounds on structs and enums", R"(
namespace ScopeGood;
public interface Named { i32 Score(); }
public struct Plain { public i32 X; }
impl Named for Plain { i32 Score() => this.X; }
public struct Box<T: Named> {
    public T Value;
    public U Convert<U: Named>(U seed, T next) => seed;
    public Pair<T, U> PairWith<U>(U other) => Pair::<T, U>(Value, other);
}
public struct Pair<A, B> { public A First; public B Second; }
public enum Option<T: Named> {
    None, Some(T),
    public U Map<U: Named>(U seed) => seed;
}
public i32 Main() {
    Plain p = Plain(3);
    Box<Plain> b = Box::<Plain>(p);
    Pair<Plain, Plain> pair = b.PairWith(p);
    Option<Plain> o = Option::<Plain>.Some(p);
    Plain converted = b.Convert(p, p);
    Plain second = pair.Second;
    Plain mapped = o.Map(p);
    return converted.Score() + second.Score() + mapped.Score();
}
)");

    const std::string prefix = "namespace ScopeBad; public struct Box<T> { public T Value; ";
    expectCode("duplicate own type parameter",
               prefix + "public U Dupe<U, U>(U x) => x; } public i32 Main() => 0;", "E0501");
    expectCode("builtin own type parameter",
               prefix + "public i32 Bad<i32>(i32 x) => x; } public i32 Main() => 0;", "E0501");
    expectCode("own parameter shadowing method name",
               prefix + "public U Id<Id>(Id x) => x; } public i32 Main() => 0;", "E0501");
    expectCode("own parameter shadowing owner parameter",
               prefix + "public T Shadow<T>(T x) => x; } public i32 Main() => 0;", "E0501");
    expectCode("enum own parameter shadowing owner parameter",
               "namespace ScopeBad; public enum Option<T> { None, Some(T), "
               "public T Shadow<T>(T x) => x; } public i32 Main() => 0;",
               "E0501");
    expectCode("enum duplicate own type parameter",
               "namespace ScopeBad; public enum Option<T> { None, Some(T), "
               "public U Dupe<U, U>(U x) => x; } public i32 Main() => 0;",
               "E0501");
    expectCode("own parameter scope ends after method",
               "namespace ScopeBad; public struct S { public i32 X; "
               "public U First<U>(U x) => x; public U Leak(U x) => x; } public i32 Main() => 0;",
               "E0205");
    expectCode("owner parameter remains visible after own method",
               "namespace ScopeBad; public struct Box<T> { public T Value; "
               "public U First<U>(U x) => x; public T GetLeak() => Missing; } "
               "public i32 Main() { Box<i32> b = Box::<i32>(1); return b.GetLeak(); }",
               "E0321");
    expectClean("interface method own parameters",
                "namespace ScopeOk; public interface I { i32 F<U>(U x); } "
                "public i32 Main() => 0;");
    expectClean("interface default method own parameters",
                "namespace ScopeOk; public interface I { i32 F<U>(U x) => 0; } "
                "public i32 Main() => 0;");
    expectClean("impl method own parameters",
                "namespace ScopeOk; public interface I { i32 F<U>(U x); } "
                "public struct S { public i32 x; } impl I for S { i32 F<U>(U x) => 0; } "
                "public i32 Main() => 0;");
    expectClean("interface const own parameters accepted",
                "namespace ScopeOk; public interface I { i32 F<const N: i32>(); } "
                "public i32 Main() => 0;");
    expectCode("impl const own parameters without generic interface method report E0229",
               "namespace ScopeBad; public interface I { i32 F(); } "
               "public struct S { public i32 x; } "
               "impl I for S { i32 F<const N: i32>() => 0; } "
               "public i32 Main() => 0;",
               "E0229");
    expectCode("interface own parameter duplicate",
               "namespace ScopeBad; public interface I { i32 F<U, U>(U x); } "
               "public i32 Main() => 0;",
               "E0501");
    expectCode("interface own parameter shadowing owner",
               "namespace ScopeBad; public interface I { i32 F<I>(I x); } "
               "public i32 Main() => 0;",
               "E0501");
    expectCode("interface own parameter shadowing receiver",
               "namespace ScopeBad; public interface I { i32 F<Self>(Self x); } "
               "public i32 Main() => 0;",
               "E0501");
    expectCode("interface own parameter unknown bound",
               "namespace ScopeBad; public interface I { i32 F<U: Missing>(U x); } "
               "public i32 Main() => 0;",
               "E0225");
    expectCode("interface own parameter non-interface bound",
               "namespace ScopeBad; public interface I { i32 F<U: i32>(U x); } "
               "public i32 Main() => 0;",
               "E0226");
    expectCode("interface own parameter duplicate bound",
               "namespace ScopeBad; public interface Named { i32 N(); } "
               "public interface I { i32 F<U: Named + Named>(U x); } "
               "public i32 Main() => 0;",
               "E0226");
    expectCode("interface own const parameter kind error",
               "namespace ScopeBad; public interface I { i32 F<const N: bool>(); } "
               "public i32 Main() => 0;",
               "E0900");
    expectCode("unknown own bound reports E0225",
               prefix + "public U Bad<U: Missing>(U x) => x; } public i32 Main() => 0;",
               "E0225");
    expectCode("non-interface own bound reports E0226",
               prefix + "public U Bad<U: i32>(U x) => x; } public i32 Main() => 0;",
               "E0226");
    expectCode("duplicate own bound reports E0226",
               "namespace ScopeBad; public interface Named { i32 Score(); } "
               "public struct S { public i32 X; public U Bad<U: Named + Named>(U x) => x; } "
               "public i32 Main() => 0;",
               "E0226");
    expectCode("type-parameter own bound reports E0226",
               "namespace ScopeBad; public struct Box<T> { public T Value; "
               "public U Bad<U: T>(U x) => x; } public i32 Main() => 0;",
               "E0226");
}

void testCombinedSubstitutionBodiesAndClones() {
    const std::string source = R"(
namespace Combine;
using std;
public struct Pair<A, B> { public A First; public B Second; }
public enum Option<T> {
    None, Some(T),
    public T UnwrapOr(T fallback) => match (this) {
        Option.None => fallback,
        Option.Some(v) => v,
    };
}
public struct Box<T> {
    public T Value;
    public Pair<T, U> Combine<U>(U seed) {
        T owner = Value;
        U local = seed;
        Box<U> wrapped = Box::<U>(local);
        Option<U> opt = Option::<U>.Some(seed);
        Pair<T, U> pair = Pair::<T, U>(owner, wrapped.Value);
        return pair;
    }
    public U Select<U>(U seed) => match (Option::<U>.Some(seed)) {
        Option.Some(v) if v == seed => v,
        Option.Some(v) => v,
        Option.None => seed,
    };
    public U ExplicitPass<U>(U seed) => this.Convert::<U>(seed, Value);
    public U Convert<U>(U seed, T value) => seed;
    public T Get() => Value;
    public U Unused<U>(U x) => x;
}
public enum Choice<T> {
    Empty, Full(T),
    public Option<U> MapChoice<U>(U value) => match (this) {
        Choice.Empty => Option::<U>.None,
        Choice.Full(v) => Option::<U>.Some(value),
    };
    public U UnusedEnum<U>(U x) => x;
}
public i32 Main() {
    mut Box<i32> b = Box::<i32>(7);
    Pair<i32, str> ps = b.Combine("tag");
    Pair<i32, i64> pi = b.Combine::<i64>(9 as i64);
    i64 selected = b.Select::<i64>(5 as i64);
    str pass = b.ExplicitPass("pass");
    Box<i64> b64 = Box::<i64>(11 as i64);
    Pair<i64, str> ps64 = b64.Combine("wide");
    Choice<i32> c = Choice::<i32>.Full(3);
    Option<str> mapped = c.MapChoice("value");
    i32 base = b.Get();
    str mappedText = mapped.UnwrapOr("missing");
    return base + ps.First + (pi.Second as i32) + (selected as i32) +
           (pass == "pass" ? 1 : 0) + (ps64.First as i32) +
           (mappedText == "value" ? 1 : 0);
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "combined substitution source analyzes cleanly");
    if (diags.hasErrors()) {
        printErrors(diags);
        return;
    }
    const StructDef* boxTmpl = templateStruct(program, "Box");
    const StructDef* pairTmpl = templateStruct(program, "Pair");
    const EnumDef* optionTmpl = templateEnum(program, "Option");
    const EnumDef* choiceTmpl = templateEnum(program, "Choice");
    const StructDef* boxI = concreteStruct(program, "Box", {"i32"});
    const StructDef* boxL = concreteStruct(program, "Box", {"i64"});
    const StructDef* boxS = concreteStruct(program, "Box", {"str"});
    const StructDef* pairIS = concreteStruct(program, "Pair", {"i32", "str"});
    const StructDef* pairIL = concreteStruct(program, "Pair", {"i32", "i64"});
    const StructDef* pairLS = concreteStruct(program, "Pair", {"i64", "str"});
    const EnumDef* optionS = concreteEnum(program, "Option", {"str"});
    const EnumDef* optionL = concreteEnum(program, "Option", {"i64"});
    const EnumDef* choiceI = concreteEnum(program, "Choice", {"i32"});
    check(boxTmpl && pairTmpl && optionTmpl && choiceTmpl && boxI && boxL && boxS &&
              pairIS && pairIL && pairLS && optionS && optionL && choiceI,
          "combined substitution concrete instances present");
    if (!(boxI && boxL && pairIS && pairIL && pairLS && optionS && optionL && choiceI)) {
        return;
    }

    const Function* combineIS = methodClone(program, boxI->id, "Combine", {"str"});
    const Function* combineIL = methodClone(program, boxI->id, "Combine", {"i64"});
    const Function* combineLS = methodClone(program, boxL->id, "Combine", {"str"});
    const Function* selectL = methodClone(program, boxI->id, "Select", {"i64"});
    const Function* explicitPass = methodClone(program, boxI->id, "ExplicitPass", {"str"});
    const Function* convertS = methodClone(program, boxI->id, "Convert", {"str"});
    const Function* getI = methodClone(program, boxI->id, "Get", {});
    const Function* mapChoiceS = methodClone(program, choiceI->id, "MapChoice", {"str"});
    check(combineIS && combineIL && combineLS && selectL && explicitPass && convertS &&
              getI && mapChoiceS,
          "expected generic method clones present");
    if (!(combineIS && combineIL && combineLS && selectL && explicitPass && convertS &&
          getI && mapChoiceS)) {
        return;
    }

    check(combineIS->isMethod && !combineIS->ownerIsEnum &&
              combineIS->ownerId == boxI->id && combineIS->ownerName == "Box",
          "Combine clone owner metadata");
    check(combineIS->templateOrigin == boxI->templateOrigin &&
              combineIS->ownerTemplateIndex == boxI->templateOrigin,
          "Combine clone template origin metadata");
    check(combineIS->typeParams.empty(),
          "Combine clone clears method template parameters");
    check(argsMatch(combineIS->typeArgs, {"i32"}) &&
              argsMatch(combineIS->methodTypeArgs, {"str"}),
          "Combine clone records owner and method type arguments");
    check(combineIS->linkName() == "Combine.Box$g1$I$Combine$mg1$S",
          "Combine<i32>.Combine<str> mangled link name");
    check(combineIL->linkName() == "Combine.Box$g1$I$Combine$mg1$L",
          "Combine<i32>.Combine<i64> distinct link name");
    check(combineLS->linkName() == "Combine.Box$g1$L$Combine$mg1$S",
          "Combine<i64>.Combine<str> distinct link name");
    check(combineIS != combineIL && combineIS != combineLS && combineIL != combineLS,
          "separate owner/method argument specializations are distinct clones");
    check(combineIS->linkName() != combineIL->linkName() &&
              combineIS->linkName() != combineLS->linkName(),
          "combined link names distinguish specializations");
    check(combineIS->returnType.kind == Type::Kind::Struct &&
              combineIS->returnType.structId == pairIS->id &&
              typeName(combineIS->returnType) == "Pair<i32, str>",
          "Combine<i32>.Combine<str> substituted return Pair<i32, str>");
    check(combineIL->returnType.structId == pairIL->id &&
              typeName(combineIL->returnType) == "Pair<i32, i64>",
          "Combine<i32>.Combine<i64> substituted return Pair<i32, i64>");
    check(combineLS->returnType.structId == pairLS->id &&
              typeName(combineLS->returnType) == "Pair<i64, str>",
          "Combine<i64>.Combine<str> substituted return Pair<i64, str>");
    check(combineIS->params.size() == 2 &&
              combineIS->params[0].name == "this" &&
              combineIS->params[0].type.structId == boxI->id &&
              argsMatch(combineIS->params[0].type.typeArgs, {"i32"}) &&
              combineIS->params[1].name == "seed" &&
              combineIS->params[1].type == Type::Str,
          "Combine clone receiver and seed parameters substituted");
    check(combineIS->params[0].mode == Mode::In, "Combine clone hidden receiver mode In");

    check(combineIS->body != nullptr, "Combine clone keeps body");
    if (combineIS->body) {
        const Stmt* ownerDecl = findDeclStmt(*combineIS->body, "owner");
        const Stmt* localDecl = findDeclStmt(*combineIS->body, "local");
        const Stmt* wrappedDecl = findDeclStmt(*combineIS->body, "wrapped");
        const Stmt* optDecl = findDeclStmt(*combineIS->body, "opt");
        const Stmt* pairDecl = findDeclStmt(*combineIS->body, "pair");
        check(ownerDecl && ownerDecl->declaredType == Type::I32,
              "Combine clone local owner substituted i32");
        check(localDecl && localDecl->declaredType == Type::Str,
              "Combine clone local local substituted str");
        check(wrappedDecl && wrappedDecl->declaredType.kind == Type::Kind::Struct &&
                  wrappedDecl->declaredType.structId == boxS->id &&
                  typeName(wrappedDecl->declaredType) == "Box<str>",
              "Combine clone local nested Box<str>");
        check(optDecl && optDecl->declaredType.kind == Type::Kind::PayloadEnum &&
                  optDecl->declaredType.enumId == optionS->id &&
                  typeName(optDecl->declaredType) == "Option<str>",
              "Combine clone local nested Option<str>");
        check(pairDecl && pairDecl->declaredType.structId == pairIS->id,
              "Combine clone local Pair<i32, str>");
        const Expr* wrappedConstruct = findConstructInStmt(*combineIS->body, "Box");
        const Expr* optionConstruct = findConstructInStmt(*combineIS->body, "Some");
        const Expr* pairConstruct = findConstructInStmt(*combineIS->body, "Pair");
        check(wrappedConstruct && wrappedConstruct->kind == Expr::Kind::Construct &&
                  wrappedConstruct->symbol == boxS->id,
              "Combine clone nested Box<U> construction concrete");
        check(optionConstruct && optionConstruct->kind == Expr::Kind::EnumConstruct &&
                  optionConstruct->enumId == optionS->id,
              "Combine clone nested Option<U>.Some construction concrete");
        check(pairConstruct && pairConstruct->kind == Expr::Kind::Construct &&
                  pairConstruct->symbol == pairIS->id,
              "Combine clone Pair<T, U> construction concrete");
        const Expr* ret = returnedExpr(combineIS);
        check(ret && ret->kind == Expr::Kind::Var && ret->name == "pair" &&
                  ret->type.structId == pairIS->id &&
                  ret->type.typeArgs.size() == 2 && ret->type.typeArgs[0] == Type::I32 &&
                  ret->type.typeArgs[1] == Type::Str,
              "Combine clone return expression has concrete Pair<i32, str> type");
    }

    check(selectL->linkName() == "Combine.Box$g1$I$Select$mg1$L",
          "Select<i64> clone link name");
    check(selectL->params.size() == 2 && selectL->params[1].type == Type::I64 &&
              selectL->returnType == Type::I64,
          "Select<i64> signature substituted");
    if (selectL->body && returnedExpr(selectL)) {
        const Expr* matchExpr = findExprKindInExpr(*returnedExpr(selectL), Expr::Kind::Match);
        check(matchExpr && matchExpr->matchArms.size() == 3,
              "Select<i64> clone retains match expression arms");
        if (matchExpr && matchExpr->matchArms.size() == 3) {
            const MatchExprArm& guarded = matchExpr->matchArms[0];
            check(guarded.patterns.size() == 1 && guarded.patterns[0].enumId == optionL->id &&
                      guarded.patterns[0].variant == 1 &&
                      guarded.patterns[0].bindings.size() == 1 &&
                      guarded.patterns[0].bindings[0].type == Type::I64,
                  "Select<i64> match pattern and binding substituted");
            check(guarded.guard && guarded.guard->kind == Expr::Kind::Binary &&
                      guarded.guard->op == TokenKind::EqEq &&
                      guarded.guard->a && guarded.guard->b &&
                      guarded.guard->a->type == Type::I64 &&
                      guarded.guard->b->type == Type::I64,
                  "Select<i64> match guard substituted to i64 variables");
        }
    }
    check(explicitPass->body && convertS != nullptr,
          "ExplicitPass<str> clone present with Convert<str>");
    if (explicitPass->body) {
        const std::vector<const Expr*> calls = callsNamed(explicitPass, "Convert");
        checkEq(calls.size(), 1, "ExplicitPass clone contains one Convert call");
        if (!calls.empty()) {
            check(calls[0]->hasExplicitTypeArgs && calls[0]->typeArgs.size() == 1 &&
                      calls[0]->typeArgs[0] == Type::Str,
                  "ExplicitPass clone explicit own argument substituted str");
            check(calls[0]->symbol == functionIndex(program, convertS),
                  "ExplicitPass clone calls Convert<str> specialization");
        }
    }
    checkEq(countMethodClones(program, boxI->id, "Convert", {"str"}), 1,
            "Convert<str> cached once despite explicit and inferred use");
    check(methodClone(program, boxI->id, "Unused", {"i32"}) == nullptr &&
              methodClone(program, boxI->id, "Unused", {"str"}) == nullptr,
          "unused generic struct method produces no clones");
    check(methodTemplate(boxTmpl, "Unused") != nullptr,
          "unused generic struct method template remains declared");
    if (const Function* unusedTmpl = methodTemplate(boxTmpl, "Unused")) {
        check(unusedTmpl->typeParams.size() == 1 &&
                  unusedTmpl->typeParams[0].name == "U",
              "unused method template retains own type parameter");
    }

    check(mapChoiceS->isMethod && mapChoiceS->ownerIsEnum &&
              mapChoiceS->ownerId == choiceI->id &&
              mapChoiceS->ownerName == "Choice",
          "enum method clone preserves enum owner metadata");
    check(mapChoiceS->typeParams.empty() &&
              argsMatch(mapChoiceS->typeArgs, {"i32"}) &&
              argsMatch(mapChoiceS->methodTypeArgs, {"str"}),
          "enum method clone records owner/method arguments");
    check(mapChoiceS->returnType.kind == Type::Kind::PayloadEnum &&
              mapChoiceS->returnType.enumId == optionS->id &&
              typeName(mapChoiceS->returnType) == "Option<str>",
          "MapChoice<i32>.MapChoice<str> returns Option<str>");
    check(mapChoiceS->linkName() == "Combine.Choice$g1$I$MapChoice$mg1$S",
          "enum generic method own-argument link name");
    if (mapChoiceS->body && returnedExpr(mapChoiceS)) {
        const Expr* matchExpr = findExprKindInExpr(*returnedExpr(mapChoiceS), Expr::Kind::Match);
        check(matchExpr && matchExpr->matchArms.size() == 2,
              "MapChoice clone retains match expression");
        if (matchExpr && matchExpr->matchArms.size() == 2) {
            const MatchExprArm& full = matchExpr->matchArms[1];
            check(full.patterns.size() == 1 && full.patterns[0].enumId == choiceI->id &&
                      full.patterns[0].bindings.size() == 1 &&
                      full.patterns[0].bindings[0].type == Type::I32,
                  "MapChoice owner binding substituted i32");
            const Expr* noneArm = full.body ? findExprKindInExpr(*full.body,
                                                                 Expr::Kind::EnumConstruct)
                                            : nullptr;
            check(noneArm && noneArm->enumId == optionS->id,
                  "MapChoice Some arm constructs Option<str>.Some");
        }
        const Expr* noneConstruct = findConstructInStmt(*mapChoiceS->body, "None");
        check(noneConstruct && noneConstruct->kind == Expr::Kind::EnumConstruct &&
                  noneConstruct->enumId == optionS->id,
              "MapChoice None arm constructs Option<str>.None");
    }
    check(methodClone(program, choiceI->id, "UnusedEnum", {"i32"}) == nullptr,
          "unused generic enum method produces no clone");
    check(methodTemplate(choiceTmpl, "UnusedEnum") != nullptr,
          "unused generic enum method template retained");

    check(getI->linkName() == "Combine.Box$g1$I$Get",
          "method without own arguments keeps existing generic owner link name");
    check(getI->typeParams.empty() && getI->methodTypeArgs.empty(),
          "method without own parameters clears/omits method args");
    const Function* mainFn = findFree(program, "Main");
    check(mainFn != nullptr, "Main present");
    (void)mainFn;
}

void testInferenceAndArguments() {
    const std::string source = R"(
namespace Infer;
using std;
public struct Box<T> { public T Value; }
public struct Pair<A, B> { public A First; public B Second; }
public struct Player {
    public i32 Score;
    public i32 Bonus;
    public U Echo<U>(U value) => value;
    public U Nested<U>(Box<U> box) => box.Value;
    public Pair<U, i32> Wrap<U>(Pair<U, i32> inPair) => inPair;
    public i64 Fixed<U>(U value, i64 fixed) => fixed;
    public U MakeOnly<U>(i32 x) => 0 as U;
    public U Same<U>(U a, U b) => a;
    public i32 Unwrap<U>(Box<U> b, U other) => 0;
    public mut void SetWith<U>(U v, i32 n) { Score = n; }
}
public struct Holder {
    public Player Lead;
    public U Choose<U>(U a, U b) => Lead.Echo(a);
}
public i32 Main() {
    mut Player p = Player(1, 2);
    mut Box<i32> b = Box::<i32>(3);
    mut Box<i64> w = Box::<i64>(4 as i64);
    i32 inferred = p.Echo(42);
    i64 explicit = p.Echo::<i64>(42);
    i32 nested = p.Nested(b);
    i64 nested64 = p.Nested::<i64>(w);
    Pair<str, i32> pair = Pair::<str, i32>("x", 5);
    Pair<str, i32> wrapped = p.Wrap(pair);
    i64 fixed = p.Fixed(7, 8);
    i64 fixedExplicit = p.Fixed::<str>("x", 9);
    bool conflict = p.Same::<i32>(1, 2) == 2;
    p.SetWith(5, 6);
    Holder h = Holder(p);
    i32 chosen = h.Choose(1, 2);
    return inferred + (explicit as i32) + nested + (nested64 as i32) +
           (wrapped.First == "x" ? 1 : 0) + (fixed as i32) + (fixedExplicit as i32) +
           (conflict ? 1 : 0) + p.Score + chosen;
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "inference source analyzes cleanly");
    if (diags.hasErrors()) {
        printErrors(diags);
        return;
    }
    const StructDef* boxI = concreteStruct(program, "Box", {"i32"});
    const StructDef* boxL = concreteStruct(program, "Box", {"i64"});
    const StructDef* player = nullptr;
    for (const auto& up : program.structs) {
        if (up && up->name == "Player" && up->templateOrigin < 0) player = up.get();
    }
    check(boxI && boxL && player, "inference owner instances present");
    if (!(boxI && boxL && player)) return;
    const Function* echoI = methodClone(program, player->id, "Echo", {"i32"});
    const Function* echoL = methodClone(program, player->id, "Echo", {"i64"});
    const Function* nestedI = methodClone(program, player->id, "Nested", {"i32"});
    const Function* nestedL = methodClone(program, player->id, "Nested", {"i64"});
    const Function* wrapS = methodClone(program, player->id, "Wrap", {"str"});
    const Function* fixedI = methodClone(program, player->id, "Fixed", {"i32"});
    const Function* fixedS = methodClone(program, player->id, "Fixed", {"str"});
    const Function* setWith = methodClone(program, player->id, "SetWith", {"i32"});
    check(echoI && echoL && nestedI && nestedL && wrapS && fixedI && fixedS && setWith,
          "inferred and explicit specializations present");
    const Function* mainFn = findFree(program, "Main");
    check(mainFn && mainFn->body != nullptr, "Main body present");
    if (mainFn && mainFn->body) {
        const Stmt* inferredDecl = findDeclStmt(*mainFn->body, "inferred");
        const Stmt* explicitDecl = findDeclStmt(*mainFn->body, "explicit");
        const Stmt* fixedDecl = findDeclStmt(*mainFn->body, "fixed");
        const Stmt* fixedExplicitDecl = findDeclStmt(*mainFn->body, "fixedExplicit");
        check(inferredDecl && inferredDecl->expr && inferredDecl->expr->kind == Expr::Kind::Call &&
                  inferredDecl->expr->symbol == functionIndex(program, echoI),
              "inferred Echo literal binds i32 specialization");
        check(explicitDecl && explicitDecl->expr &&
                  explicitDecl->expr->kind == Expr::Kind::Call &&
                  explicitDecl->expr->symbol == functionIndex(program, echoL),
              "explicit Echo::<i64> binds i64 specialization");
        if (fixedDecl && fixedDecl->expr && fixedDecl->expr->kind == Expr::Kind::Call) {
            const Expr& call = *fixedDecl->expr;
            check(call.symbol == functionIndex(program, fixedI) && call.args.size() == 3,
                  "Fixed(7, 8) inferred U i32");
            if (call.args.size() == 3) {
                check(call.args[1]->type == Type::I32 &&
                          call.args[2]->type == Type::I64,
                      "fixed concrete i64 parameter still adapts literal after owner substitution");
            }
        }
        if (fixedExplicitDecl && fixedExplicitDecl->expr &&
            fixedExplicitDecl->expr->kind == Expr::Kind::Call) {
            const Expr& call = *fixedExplicitDecl->expr;
            check(call.symbol == functionIndex(program, fixedS) && call.args.size() == 3,
                  "Fixed::<str> binds str specialization");
            if (call.args.size() == 3) {
                check(call.args[1]->type == Type::Str && call.args[2]->type == Type::I64,
                      "explicit own argument substitutes parameter type and adapts i64 literal");
            }
        }
    }
    check(methodClone(program, player->id, "MakeOnly", {"i32"}) == nullptr,
          "return-only method parameter never inferred from return type");
    check(methodClone(program, player->id, "Same", {"i32"}) != nullptr,
          "explicit Same<i32> specialization present");
    check(wrapS != nullptr && wrapS->params.size() == 2 &&
              wrapS->params[1].type.kind == Type::Kind::Struct &&
              wrapS->params[1].type.name == "Pair" &&
              argsMatch(wrapS->params[1].type.typeArgs, {"str", "i32"}) &&
              wrapS->returnType.kind == Type::Kind::Struct &&
              argsMatch(wrapS->returnType.typeArgs, {"str", "i32"}),
          "Wrap inference substitutes owner i32 and own U str through Pair<U, i32>");
    check(nestedI && nestedI->params[1].type.kind == Type::Kind::Struct &&
              nestedI->params[1].type.name == "Box" &&
              argsMatch(nestedI->params[1].type.typeArgs, {"i32"}),
          "Nested(Box<i32>) infers U i32 through Box<U>");
    check(nestedL && nestedL->params[1].type.structId == boxL->id,
          "Nested::<i64>(Box<i64>) uses i64 specialization");

    expectCode("missing own inference on struct method",
               "namespace InferBad; public struct S { public i32 X; "
               "public U Make<U>(i32 seed) => seed as U; } "
               "public i32 Main() { S s = S(0); s.Make(1); return 0; }",
               "E0504");
    expectCode("missing own inference on enum method",
               "namespace InferBad; public enum Option<T> { None, Some(T), "
               "public U Make<U>(i32 seed) => seed as U; } "
               "public i32 Main() { Option<i32> o = Option::<i32>.None; o.Make(1); return 0; }",
               "E0504");
    expectCode("return-only own parameter not inferred",
               "namespace InferBad; public struct S { public i32 X; "
               "public U Make<U>(i32 seed) => 0 as U; } "
               "public i32 Main() { S s = S(0); i64 v = s.Make(1); return 0; }",
               "E0504");
    expectCode("conflicting own inference",
               "namespace InferBad; public struct S { public i32 X; "
               "public U Same<U>(U a, U b) => a; } "
               "public i32 Main() { S s = S(0); s.Same(1, 2 as i64); return 0; }",
               "E0505");
    expectCode("conflicting nested pattern inference",
               "namespace InferBad; public struct Box<T> { public T V; } "
               "public struct S { public i32 X; public U Pick<U>(Box<U> b, U x) => x; } "
               "public i32 Main() { S s = S(0); Box<i32> b = Box::<i32>(1); "
               "s.Pick(b, 2 as i64); return 0; }",
               "E0505");
    expectCode("owner argument not re-inferred by value relationship",
               "namespace InferBad; public struct Pair<A, B> { public A First; public B Second; } "
               "public struct Box<T> { public T V; "
               "public Pair<T, U> Wrap<U>(Pair<U, T> p) => Pair::<T, U>(V, p.First); } "
               "public i32 Main() { Box<i32> b = Box::<i32>(1); "
               "Pair<str, i64> p = Pair::<str, i64>(\"x\", 2 as i64); b.Wrap(p); return 0; }",
               "E0310");
    expectCode("partial explicit own type arguments",
               "namespace InferBad; public struct S { public i32 X; "
               "public U Pick<U, V>(U a, V b) => a; } "
               "public i32 Main() { S s = S(0); s.Pick::<i32>(1, \"x\"); return 0; }",
               "E0502");
    expectCode("extra explicit own type arguments",
               "namespace InferBad; public struct S { public i32 X; "
               "public U Pick<U>(U a) => a; } "
               "public i32 Main() { S s = S(0); s.Pick::<i32, i64>(1); return 0; }",
               "E0502");
    expectCode("explicit type arguments on non-generic method",
               "namespace InferBad; public struct S { public i32 X; public i32 Get() => X; } "
               "public i32 Main() { S s = S(0); return s.Get::<i32>(); }",
               "E0502");
    expectCode("explicit type arguments repeat owner argument",
               "namespace InferBad; public struct Box<T> { public T V; public T Get() => V; } "
               "public i32 Main() { Box<i32> b = Box::<i32>(1); return b.Get::<i32>(); }",
               "E0502");
    expectCode("void explicit own type argument",
               "namespace InferBad; public struct S { public i32 X; "
               "public U Pick<U>(U a) => a; } "
               "public i32 Main() { S s = S(0); s.Pick::<void>(1); return 0; }",
               "E0503");
    expectCode("buffer explicit own type argument",
               "namespace InferBad; public struct S { public i32 X; "
               "public U Pick<U>(U a) => a; } "
               "public i32 Main() { S s = S(0); s.Pick::<buffer>(1); return 0; }",
               "E0503");
    expectCode("void inferred own type argument",
               "namespace InferBad; public struct S { public i32 X; "
               "public U Pick<U>(U a) => a; } private void Noop() {} "
               "public i32 Main() { S s = S(0); s.Pick(Noop()); return 0; }",
               "E0503");
    expectCode("buffer inferred own type argument",
               "namespace InferBad; using std; public struct S { public i32 X; "
               "public U Pick<U>(U a) => a; } "
               "public i32 Main() { S s = S(0); mut buffer b = Buffer.New(4); "
               "s.Pick(b); return 0; }",
               "E0503");
    {
        Diagnostics manualDiags;
        Program manual;
        auto owner = std::make_unique<StructDef>();
        owner->name = "S";
        owner->namespaceName = "Manual";
        owner->isPublic = true;
        StructField field;
        field.name = "X";
        field.type = Type::I32;
        field.isPublic = true;
        owner->fields.push_back(field);
        owner->id = 0;
        auto method = std::make_unique<Function>();
        method->name = "Bad";
        method->namespaceName = "Manual";
        method->isPublic = true;
        method->isMethod = true;
        method->ownerId = 0;
        method->ownerName = "S";
        method->returnType = Type::I32;
        Param receiver;
        receiver.name = "this";
        receiver.type = concreteStructType(*owner);
        receiver.mode = Mode::In;
        method->params.push_back(receiver);
        Param param;
        param.name = "value";
        param.type = Type::typeParam("U");
        param.mode = Mode::Value;
        method->params.push_back(param);
        manual.structs.push_back(std::move(owner));
        manual.functions.push_back(std::move(method));
        auto mainFn = std::make_unique<Function>();
        mainFn->name = "Main";
        mainFn->namespaceName = "Manual";
        mainFn->isPublic = true;
        mainFn->returnType = Type::I32;
        manual.functions.push_back(std::move(mainFn));
        Sema sema(manual, manualDiags, false);
        sema.analyze();
        check(hasCode(manualDiags, "E0503"),
              "unresolved type parameter in method signature reports E0503");
    }

    expectCode("generic method arity mismatch",
               "namespace InferBad; public struct S { public i32 X; "
               "public U Pick<U>(U a, i32 n) => a; } "
               "public i32 Main() { S s = S(0); s.Pick(1, 2, 3); return 0; }",
               "E0331");
    expectCode("generic method argument type mismatch",
               "namespace InferBad; public struct S { public i32 X; "
               "public U Pick<U>(U a, i64 n) => a; } "
               "public i32 Main() { S s = S(0); s.Pick::<i32>(1, \"x\"); return 0; }",
               "E0310");
    expectCode("generic method argument mode mismatch",
               "namespace InferBad; public struct S { public i32 X; "
               "public i32 Add<U>(in U a) => X; } "
               "public i32 Main() { S s = S(0); mut i32 v = 1; return s.Add(ref v); }",
               "E0360");
    expectCode("generic method borrow conflict includes receiver",
               "namespace InferBad; public struct S { public i32 X; "
               "public mut i32 Touch<U>(in U a, in U b) => X; } "
               "public i32 Main() { mut S s = S(1); return s.Touch(in s, in s); }",
               "E0363");
    expectCode("mut generic method on immutable receiver",
               "namespace InferBad; public struct S { public i32 X; "
               "public mut void Set<U>(U v) { X = X + 1; } } "
               "public i32 Main() { S s = S(0); s.Set(1); return 0; }",
               "E0405");
    expectClean("rvalue receiver generic method",
                "namespace InferGood; public struct S { public i32 X; "
                "public U Pick<U>(U x) => x; } private S Make() => S(0); "
                "public i32 Main() { Make().Pick(1); return 0; }");
    expectCode("mut rvalue receiver generic method",
               "namespace InferBad; public struct S { public i32 X; "
               "public mut U Pick<U>(U x) => x; } private S Make() => S(0); "
               "public i32 Main() { Make().Pick(1); return 0; }",
               "E0406");
    expectCode("readonly receiver assignment in own-parameter method",
               "namespace InferBad; public struct S { public i32 X; "
               "public i32 Bad<U>(U x) { this = S(1); return 0; } } "
               "public i32 Main() { S s = S(0); return s.Bad(1); }",
               "E0407");
    expectCode("unknown method after generic specialization",
               "namespace InferBad; public struct S { public i32 X; "
               "public U Pick<U>(U x) => x; } "
               "public i32 Main() { S s = S(0); s.Missing(1); return 0; }",
               "E0403");
    expectFileCode("private generic method across namespaces",
                   {"namespace Lib; public struct Box<T> { public T V; "
                    "private U Hidden<U>(U x) => x; }",
                    "namespace App; using Lib; public i32 Main() { "
                    "Box<i32> b = Box::<i32>(1); b.Hidden(\"x\"); return 0; }"},
                   "E0404");
    expectFileCode("private generic enum method across namespaces",
                   {"namespace Lib; public enum Option<T> { None, Some(T), "
                    "private U Hidden<U>(U x) => x; public U Expose<U>(U x) => this.Hidden(x); }",
                    "namespace App; using Lib; public i32 Main() { "
                    "Option<i32> o = Option::<i32>.None; o.Hidden(\"x\"); return 0; }"},
                   "E0404");
    expectFileClean("private generic method same namespace across files",
                    {"namespace Lib; public struct Box<T> { public T V; "
                     "private U Hidden<U>(U x) => x; public U Expose<U>(U x) => this.Hidden(x); }",
                     "namespace Lib; public str Peer(Box<i32> b) => b.Hidden(\"peer\");",
                     "namespace App; using Lib; public i32 Main() { "
                     "Box<i32> b = Box::<i32>(1); return (Peer(b) == \"peer\" && "
                     "b.Expose(\"ok\") == \"ok\") ? 0 : 1; }"});
}

void testCacheIdentityRecursionAndGrowth() {
    const std::string source = R"(
namespace Cache;
public struct Pair<A, B> { public A First; public B Second; }
public struct S {
    public i32 X;
    public U Id<U>(U x) => x;
    public i32 Fact<U>(U seed, i32 n) => n <= 1 ? 1 : n * this.Fact(seed, n - 1);
    public i32 MutualA<U>(U seed, i32 n) => n <= 0 ? 0 : 1 + this.MutualB(seed, n - 1);
    public i32 MutualB<U>(U seed, i32 n) => n <= 0 ? 10 : 2 + this.MutualA(seed, n - 1);
}
public enum Option<T> {
    None, Some(T),
    public i32 Count<U>(U seed, i32 n) => n <= 0 ? 0 : 1 + this.Count(seed, n - 1);
}
public i32 Main() {
    S s = S(1);
    i32 a = s.Id::<i32>(1);
    i64 b = s.Id::<i64>(2 as i64);
    str c = s.Id::<str>("x");
    i32 f = s.Fact("seed", 4);
    i32 m = s.MutualA(1, 3);
    Option<i32> o = Option::<i32>.Some(2);
    i32 n = o.Count("seed", 2);
    return a + (b as i32) + (c == "x" ? 1 : 0) + f + m + n;
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "cache/recursion source analyzes cleanly");
    if (diags.hasErrors()) {
        printErrors(diags);
        return;
    }
    const StructDef* s = nullptr;
    for (const auto& up : program.structs) {
        if (up && up->name == "S" && up->templateOrigin < 0) s = up.get();
    }
    const EnumDef* optI = concreteEnum(program, "Option", {"i32"});
    check(s && optI, "cache owner instances present");
    if (!(s && optI)) return;
    const Function* idI = methodClone(program, s->id, "Id", {"i32"});
    const Function* idL = methodClone(program, s->id, "Id", {"i64"});
    const Function* idS = methodClone(program, s->id, "Id", {"str"});
    check(idI && idL && idS && idI != idL && idI != idS && idL != idS,
          "same owner method arguments create distinct cached clones");
    checkEq(countMethodClones(program, s->id, "Id", {"i32"}), 1,
            "same owner and method arguments cached once");
    check(idI && idI->linkName() == "Cache.S$Id$mg1$I",
          "concrete owner method own arguments link name");
    check(idL && idL->linkName() == "Cache.S$Id$mg1$L",
          "concrete owner method i64 link name");
    check(idS && idS->linkName() == "Cache.S$Id$mg1$S",
          "concrete owner method str link name");
    const Function* fact = methodClone(program, s->id, "Fact", {"str"});
    check(fact && countMethodClones(program, s->id, "Fact", {"str"}) == 1,
          "same-key recursive generic method cached once");
    if (fact) {
        const std::vector<int> symbols = callSymbolsNamed(fact, "Fact");
        checkEq(symbols.size(), 1, "Fact clone contains one recursive call");
        if (!symbols.empty()) {
            check(symbols[0] == functionIndex(program, fact),
                  "same-key recursive generic method reuses its clone");
        }
    }
    const Function* mutualA = methodClone(program, s->id, "MutualA", {"i32"});
    const Function* mutualB = methodClone(program, s->id, "MutualB", {"i32"});
    check(mutualA && mutualB && countMethodClones(program, s->id, "MutualA", {"i32"}) == 1 &&
              countMethodClones(program, s->id, "MutualB", {"i32"}) == 1,
          "mutually recursive own-parameter methods cached once each");
    if (mutualA && mutualB) {
        const std::vector<int> aCalls = callSymbolsNamed(mutualA, "MutualB");
        const std::vector<int> bCalls = callSymbolsNamed(mutualB, "MutualA");
        check(aCalls.size() == 1 && aCalls[0] == functionIndex(program, mutualB),
              "MutualA clone calls MutualB specialization clone");
        check(bCalls.size() == 1 && bCalls[0] == functionIndex(program, mutualA),
              "MutualB clone calls MutualA specialization clone");
    }
    const Function* count = methodClone(program, optI->id, "Count", {"str"});
    check(count && countMethodClones(program, optI->id, "Count", {"str"}) == 1,
          "same-key recursive generic enum method cached once");
    if (count) {
        const std::vector<int> symbols = callSymbolsNamed(count, "Count");
        check(symbols.size() == 1 && symbols[0] == functionIndex(program, count),
              "recursive generic enum method reuses its own clone");
    }

    expectCode("growing own-argument recursion reports E0506", R"(
namespace CacheBad;
public struct Box<T> { public T V; }
public struct Spawner {
    public i32 X;
    public i32 Loop<U>(U seed) => this.Loop::<Box<U>>(Box::<U>(seed));
}
public i32 Main() { Spawner s = Spawner(0); return s.Loop(1); }
)", "E0506");
    expectCode("growing enum own-argument recursion reports E0506", R"(
namespace CacheBad;
public struct Box<T> { public T V; }
public enum Option<T> {
    None, Some(T),
    public i32 Loop<U>(U seed) => this.Loop::<Box<U>>(Box::<U>(seed));
}
public i32 Main() { Option<i32> o = Option::<i32>.None; return o.Loop(1); }
)", "E0506");
    expectCode("growing mixed owner and method arguments reports E0506", R"(
namespace CacheBad;
public struct Box<T> {
    public T V;
    public i32 Loop<U>(U seed) {
        Box<Box<U>> b = Box::<Box<U>>(Box::<U>(seed));
        return b.Loop(seed);
    }
}
public i32 Main() { Box<i32> b = Box::<i32>(1); return b.Loop("s"); }
)", "E0506");

    Diagnostics filesDiags;
    Program multi = analyzeFiles({
        "namespace A; public struct Host { public i32 X; public U Id<U>(U x) => x; }",
        "namespace B; public struct Host { public i32 X; public U Id<U>(U x) => x; }",
        "namespace C; using A; using B; public i32 Main() { "
        "A.Host a = A.Host(1); B.Host b = B.Host(2); "
        "return a.Id(3) + b.Id(4); }",
    }, filesDiags);
    check(!filesDiags.hasErrors(), "same-named owners in different namespaces analyze cleanly");
    if (!filesDiags.hasErrors()) {
        const Function* aId = functionByLinkName(multi, "A.Host$Id$mg1$I");
        const Function* bId = functionByLinkName(multi, "B.Host$Id$mg1$I");
        check(aId && bId && aId != bId && aId->linkName() != bId->linkName(),
              "same owner/method args in different namespaces produce distinct clones and links");
        check(countMethodClones(multi, aId ? aId->ownerId : -1, "Id", {"i32"}) == 1,
              "namespace A Host.Id cached once");
    }

    Diagnostics enumStructDiags;
    Program mixed = analyzeFiles({
        "namespace N; public struct Host { public i32 X; public U Id<U>(U x) => x; }",
        "namespace N; public enum HostE { A, B, public U Id<U>(U x) => x; }",
        "namespace App; using N; public i32 Main() { "
        "N.Host h = N.Host(1); N.HostE e = N.HostE.A; "
        "return h.Id::<i32>(1) + e.Id::<i32>(2); }",
    }, enumStructDiags);
    check(!enumStructDiags.hasErrors(), "struct and enum own-parameter methods analyze cleanly");
    if (!enumStructDiags.hasErrors()) {
        const Function* structClone = functionByLinkName(mixed, "N.Host$Id$mg1$I");
        const Function* enumClone = functionByLinkName(mixed, "N.HostE$Id$mg1$I");
        check(structClone && enumClone && structClone != enumClone &&
                  structClone->ownerIsEnum == false && enumClone->ownerIsEnum == true,
              "struct and enum generic method clones remain distinct");
        checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(structClone ? structClone->ownerId : -1)),
                static_cast<std::uint64_t>(static_cast<std::uint32_t>(enumClone ? enumClone->ownerId : -2)),
                "struct and enum id-0 owner ids coexist");
    }
}

void testBoundsAndProvenance() {
    const std::string source = R"(
namespace Bound;
public interface Named { i32 Score(); }
public interface Ranked : Named { i32 Rank(); i32 Weighted() => this.Rank() * 10 + this.Score(); }
public interface Other { i32 Score(); }
public interface Left { i32 Pick(); }
public interface Right { i32 Pick(); }
public struct Player { public i32 score; public i32 Score() => 1000; }
impl Named for Player { i32 Score() => this.score; }
impl Ranked for Player { i32 Rank() => this.score / 10; }
public struct Tricky { public i32 x; public i32 Score() => this.x + 1000; }
impl Named for Tricky { i32 Score() => this.x + 1; }
impl Other for Tricky { i32 Score() => this.x + 50; }
public struct Both { public i32 x; public i32 Pick() => 9999; }
impl Left for Both { i32 Pick() => this.x + 10; }
impl Right for Both { i32 Pick() => this.x + 100; }
public struct Box<T: Named> {
    public T Value;
    public i32 Read<U: Named>(in U other) => this.Value.Score() + other.Score();
    public i32 Locals<U: Named>(U extra) {
        T owner = this.Value;
        U own = extra;
        return owner.Score() + own.Score();
    }
    public U Forward<U: Ranked>(U seed) => seed;
}
public struct RankedHost {
    public i32 X;
    public i32 Weighted<U: Ranked>(in U other) => other.Weighted();
}
public enum Wrap<T: Named> {
    Empty, Full(T),
    public i32 ScoreBoth<U: Named>(in U extra) => match (this) {
        Wrap.Full(v) => v.Score() + extra.Score(),
        Wrap.Empty => extra.Score(),
    };
}
public struct Host {
    public i32 X;
    public i32 Picked<U: Left + Right>(in U value) => Left.Pick(value) + Right.Pick(value);
}
public i32 Main() {
    Player p = Player(43);
    Tricky t = Tricky(7);
    Both b = Both(5);
    Box<Tricky> box = Box::<Tricky>(t);
    Wrap<Tricky> wrap = Wrap::<Tricky>.Full(t);
    Host h = Host(0);
    RankedHost rh = RankedHost(0);
    i32 read = box.Read(in t);
    i32 local = box.Locals(t);
    i32 both = wrap.ScoreBoth(in t);
    i32 picked = h.Picked(in b);
    i32 weighted = rh.Weighted(in p);
    return read + local + both + picked + weighted;
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "bounded generic methods source analyzes cleanly");
    if (diags.hasErrors()) {
        printErrors(diags);
        return;
    }
    const StructDef* boxTmpl = templateStruct(program, "Box");
    const EnumDef* wrapTmpl = templateEnum(program, "Wrap");
    const StructDef* boxTricky = concreteStruct(program, "Box", {"Tricky"});

    const EnumDef* wrapTricky = concreteEnum(program, "Wrap", {"Tricky"});
    const StructDef* player = nullptr;
    const StructDef* tricky = nullptr;
    const StructDef* both = nullptr;
    const StructDef* rankedHost = nullptr;
    for (const auto& up : program.structs) {
        if (!up) continue;
        if (up->name == "Player" && up->templateOrigin < 0) player = up.get();
        if (up->name == "Tricky" && up->templateOrigin < 0) tricky = up.get();
        if (up->name == "Both" && up->templateOrigin < 0) both = up.get();
        if (up->name == "RankedHost" && up->templateOrigin < 0) rankedHost = up.get();
    }
    check(boxTmpl && wrapTmpl && boxTricky && wrapTricky && player && tricky && both &&
              rankedHost,
          "bounded generic method concrete owners present");
    const Function* convert = methodTemplate(boxTmpl, "Read");
    check(convert && convert->typeParams.size() == 1 &&
              convert->typeParams[0].name == "U" &&
              convert->typeParams[0].bounds.size() == 1 &&
              convert->typeParams[0].bounds[0].resolvedName == "Bound.Named" &&
              convert->typeParams[0].bounds[0].interfaceId >= 0,
          "own bound on method template resolved to interface identity");
    if (convert) {
        const TypeParam& ownerParam = boxTmpl && !boxTmpl->typeParams.empty()
                                          ? boxTmpl->typeParams[0]
                                          : TypeParam{};
        check(!boxTmpl->typeParams.empty() &&
                  ownerParam.bounds.size() == 1 &&
                  ownerParam.bounds[0].resolvedName == "Bound.Named",
              "owner bound on generic owner template resolved");
        check(convert->params.size() == 2 &&
                  convert->params[1].type == Type::typeParam("U") &&
                  convert->typeParams[0].bounds[0].interfaceId ==
                      (boxTmpl->typeParams.empty() || boxTmpl->typeParams[0].bounds.empty()
                           ? -2
                           : boxTmpl->typeParams[0].bounds[0].interfaceId),
              "owner and own Named bounds resolve to same interface id");
    }
    const Function* readTricky = methodClone(program, boxTricky ? boxTricky->id : -1,
                                             "Read", {"Tricky"});
    const Function* localsTricky = methodClone(program, boxTricky ? boxTricky->id : -1,
                                               "Locals", {"Tricky"});
    const Function* scoreBoth = methodClone(program, wrapTricky ? wrapTricky->id : -1,
                                            "ScoreBoth", {"Tricky"});
    const Function* weightedPlayer = methodClone(program, rankedHost ? rankedHost->id : -1,
                                                 "Weighted", {"Player"});
    const StructDef* hostOwner = nullptr;
    for (const auto& up : program.structs) {
        if (up && up->name == "Host" && up->templateOrigin < 0) hostOwner = up.get();
    }
    const Function* pickedBoth = methodClone(program, hostOwner ? hostOwner->id : -1,
                                             "Picked", {"Both"});
    const Function* namedScore = nullptr;
    const Function* otherScore = nullptr;
    const Function* inherentTricky = nullptr;
    for (const auto& up : program.functions) {
        if (!up) continue;
        if (up->isMethod && up->name == "Score" && up->methodKind == MethodKind::InterfaceImpl) {
            if (up->ownerName == "Tricky" && up->interfaceName == "Named") namedScore = up.get();
            if (up->ownerName == "Tricky" && up->interfaceName == "Other") otherScore = up.get();
        }
        if (up->isMethod && !up->isInterfaceMethod() && up->ownerName == "Tricky" &&
            up->name == "Score" && up->typeParams.empty()) {
            inherentTricky = up.get();
        }
    }
    const Function* rankedWeighted = nullptr;
    for (const auto& up : program.functions) {
        if (up && up->isMethod && up->name == "Weighted" &&
            up->methodKind == MethodKind::SynthesizedDefault &&
            up->ownerName == "Player") {
            rankedWeighted = up.get();
        }
    }
    const Function* leftPick = nullptr;
    const Function* rightPick = nullptr;
    for (const auto& up : program.functions) {
        if (!up || !up->isMethod || up->name != "Pick") continue;
        if (up->ownerName == "Both" && up->interfaceName == "Left") leftPick = up.get();
        if (up->ownerName == "Both" && up->interfaceName == "Right") rightPick = up.get();
    }
    check(readTricky && localsTricky && scoreBoth && weightedPlayer && pickedBoth &&
              namedScore && otherScore && inherentTricky && rankedWeighted && leftPick &&
              rightPick,
          "bounded generic method clones and interface impl targets present");
    if (!(readTricky && localsTricky && scoreBoth && weightedPlayer && pickedBoth &&
          namedScore && otherScore && inherentTricky && rankedWeighted && leftPick &&
          rightPick)) {
        return;
    }
    const int namedIndex = functionIndex(program, namedScore);
    const int otherIndex = functionIndex(program, otherScore);
    const int inherentIndex = functionIndex(program, inherentTricky);
    auto checkScoreCalls = [&](const Function* clone, std::size_t expectedCount,
                               const std::string& label) {
        const std::vector<int> calls = callSymbolsNamed(clone, "Score");
        checkEq(calls.size(), expectedCount, label + " Score call count");
        for (const int symbol : calls) {
            checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(symbol)),
                    static_cast<std::uint64_t>(static_cast<std::uint32_t>(namedIndex)),
                    label + " Score dispatch to Named impl");
            check(symbol != inherentIndex && symbol != otherIndex,
                  label + " bound dispatch ignores same-named inherent/other impl");
        }
    };
    checkScoreCalls(readTricky, 2, "Box<Tricky>.Read<Tricky>");
    checkScoreCalls(localsTricky, 2, "Box<Tricky>.Locals<Tricky>");
    checkScoreCalls(scoreBoth, 3, "Wrap<Tricky>.ScoreBoth<Tricky>");

    const std::vector<int> weightedCalls = callSymbolsNamed(weightedPlayer, "Weighted");
    checkEq(weightedCalls.size(), 1, "WeightedPlayer has one Weighted call");
    if (!weightedCalls.empty()) {
        checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(weightedCalls[0])),
                static_cast<std::uint64_t>(static_cast<std::uint32_t>(functionIndex(program, rankedWeighted))),
                "owner+own bound supertrait default dispatch");
    }
    const std::vector<int> pickCalls = callSymbolsNamed(pickedBoth, "Pick");
    checkEq(pickCalls.size(), 2, "PickedBoth has two Pick calls");
    if (pickCalls.size() == 2) {
        check(pickCalls[0] == functionIndex(program, leftPick) &&
                  pickCalls[1] == functionIndex(program, rightPick),
              "bounded own UFCS calls dispatch declared interfaces not inherent Pick");
    }
    const Function* mainFn = findFree(program, "Main");
    check(mainFn != nullptr, "bounds Main present");
    (void)mainFn;

    expectCode("own method bound missing on concrete argument", R"(
namespace BoundBad;
public interface Named { i32 Score(); }
public struct Good { public i32 x; }
impl Named for Good { i32 Score() => this.x; }
public struct Bad { public i32 x; }
public struct Host {
    public i32 X;
    public i32 Use<U: Named>(in U value) => value.Score();
}
public i32 Main() { Host h = Host(0); Bad b = Bad(1); return h.Use(b); }
)", "E0230");
    expectCode("owner bound missing through own-parameter method call", R"(
namespace BoundBad;
public interface Named { i32 Score(); }
public struct Bad { public i32 x; }
public struct Box<T: Named> {
    public T V;
    public i32 Read<U>(U seed) => this.V.Score();
}
public i32 Main() { Box<Bad> b = Box::<Bad>(Bad(1)); return b.Read(0); }
)", "E0230");
    expectCode("own supertrait bound missing on concrete argument", R"(
namespace BoundBad;
public interface Named { i32 Score(); }
public interface Ranked : Named { i32 Rank(); }
public struct OnlyNamed { public i32 x; }
impl Named for OnlyNamed { i32 Score() => this.x; }
public struct Host {
    public i32 X;
    public i32 Use<U: Ranked>(in U value) => value.Rank();
}
public i32 Main() { Host h = Host(0); OnlyNamed o = OnlyNamed(1); return h.Use(o); }
)", "E0230");
    expectCode("ambiguous own bounds report E0231 against inherent method", R"(
namespace BoundBad;
public interface Left { i32 Pick(); }
public interface Right { i32 Pick(); }
public struct Both { public i32 x; public i32 Pick() => 999; }
impl Left for Both { i32 Pick() => this.x; }
impl Right for Both { i32 Pick() => this.x + 10; }
public struct Host {
    public i32 X;
    public i32 Choose<U: Left + Right>(in U u) => u.Pick();
}
public i32 Main() { Host h = Host(0); Both b = Both(5); return h.Choose(b); }
)", "E0231");
    {
        const std::string dedupSource = R"(
namespace BoundDedup;
public interface Named { i32 Score(); }
public struct Good { public i32 x; }
impl Named for Good { i32 Score() => this.x; }
public struct Bad { public i32 x; }
public struct Host {
    public i32 X;
    public i32 Use<U: Named>(in U value) => value.Score();
}
public i32 Main() {
    Host h = Host(0);
    Bad b = Bad(1);
    h.Use(b);
    return h.Use(b);
}
)";
        Diagnostics dedupDiags;
        analyze(dedupSource, dedupDiags);
        check(hasCode(dedupDiags, "E0230"), "failing method bound reports E0230");
        check(hasMessageContaining(dedupDiags, "Bad"),
              "failing method bound diagnostic names the failing argument type");
        checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(countCode(dedupDiags, "E0230"))),
                1, "failing method bound specialization reports E0230 once");
    }
}

void testManglingAndIdentityHelpers() {
    Program program;
    const Type i32 = Type::I32;
    const Type i64 = Type::I64;
    const Type str = Type::Str;
    const Type boolT = Type::Bool;
    const Type boxI32 = [&] {
        Type t = Type::structType(-1, "Box");
        t.typeArgs = {Type::I32};
        t.hasExplicitTypeArgs = true;
        return t;
    }();
    const Type pairIL = [&] {
        Type t = Type::structType(-1, "Pair");
        t.typeArgs = {Type::I32, Type::I64};
        t.hasExplicitTypeArgs = true;
        return t;
    }();
    const Type nestedBox = [&] {
        Type t = Type::structType(-1, "Box");
        t.typeArgs = {boxI32};
        t.hasExplicitTypeArgs = true;
        return t;
    }();

    check(genericMethodArgsKey({i32}, {i64}, program) !=
              genericMethodArgsKey({i64}, {i32}, program),
          "method args key distinguishes owner and method tuples");
    check(genericMethodArgsKey({i32}, {i64}, program) !=
              genericMethodArgsKey({i32, i64}, {}, program),
          "method args key separates populated method tuple from owner-only tuple");
    check(genericMethodArgsKey({i32}, {i64}, program) !=
              genericMethodArgsKey({i32}, {i64, i64}, program),
          "method args key includes method argument count");
    check(genericMethodArgsKey({i32}, {}, program) == genericArgsKey({i32}, program),
          "empty method tuple keeps existing owner args key");
    check(genericMethodArgsKey({boxI32}, {pairIL}, program) !=
              genericMethodArgsKey({nestedBox}, {pairIL}, program),
          "nested owner tuple distinct in method args key");
    check(genericMethodArgsKey({i32}, {nestedBox}, program) !=
              genericMethodArgsKey({i32}, {boxI32}, program),
          "nested method tuple distinct in method args key");

    check(genericMethodDisplayName("Box", {i32}, "Convert", {i64}) ==
              "Box<i32>.Convert<i64>",
          "generic method display name");
    check(genericMethodDisplayName("Player", {}, "Describe", {str}) ==
              "Player.Describe<str>",
          "concrete owner generic method display name");
    check(genericMethodDisplayName("Box", {i32}, "Get", {}) == "Box<i32>.Get",
          "method without own args display name unchanged");

    const auto bindings = combineMethodTypeBindings(
        {TypeParam{"T", {}, {}}, TypeParam{"A", {}, {}}}, {i32, i64},
        {TypeParam{"U", {}, {}}, TypeParam{"V", {}, {}}}, {str, boolT});
    check(bindings.size() == 4 && bindings.at("T") == i32 && bindings.at("A") == i64 &&
              bindings.at("U") == str && bindings.at("V") == boolT,
          "combined owner and method binding map");
    Type nestedType = Type::structType(-1, "Pair");
    nestedType.typeArgs = {Type::typeParam("T"),
                           Type::structType(-1, "Box")};
    nestedType.typeArgs[1].typeArgs = {Type::typeParam("U")};
    nestedType.hasExplicitTypeArgs = true;
    const Type substituted = substituteTypeParams(nestedType, bindings);
    check(substituted.typeArgs.size() == 2 && substituted.typeArgs[0] == i32 &&
              substituted.typeArgs[1].name == "Box" &&
              substituted.typeArgs[1].typeArgs.size() == 1 &&
              substituted.typeArgs[1].typeArgs[0] == str,
          "combined bindings substitute nested owner and method parameters");

    StructDef player;
    player.name = "Player";
    player.namespaceName = "M";
    check(genericMethodLinkName(player, {}, "Describe", {i64}, program) ==
              "M.Player$Describe$mg1$L",
          "concrete owner own-args link name format");
    check(genericMethodLinkName(player, {}, "Get", {}, program) == "M.Player$Get",
          "concrete owner no-own-args link name unchanged");
    check(genericMethodLinkName(player, {}, "Get", {}, program) ==
              genericMethodLinkName(player, {}, "Get", program),
          "no-own-args link matches legacy overload");
    StructDef box;
    box.name = "Box";
    box.namespaceName = "M";
    check(genericMethodLinkName(box, {i32}, "Convert", {i64}, program) ==
              "M.Box$g1$I$Convert$mg1$L",
          "generic owner plus own method args link name format");
    check(genericMethodLinkName(box, {i32}, "Get", {}, program) == "M.Box$g1$I$Get",
          "generic owner no-own-args link name unchanged");
    check(genericMethodLinkName(box, {i32}, "Convert", {i64}, program) !=
              genericMethodLinkName(box, {i64}, "Convert", {i32}, program),
          "owner and method argument split encoded distinctly in link name");
    check(genericMethodLinkName(box, {i32}, "Convert", {i64}, program) !=
              genericMethodLinkName(box, {i32}, "ConvertAll", {i64}, program),
          "method name boundary distinct from method arg segment");
    check(genericMethodLinkName(box, {i32}, "Convert", {i64}, program) !=
              genericMethodLinkName(box, {i32}, "mg1", {i64}, program),
          "method name resembling argument marker cannot collide");
    check(genericMethodLinkName(box, {i32}, "Convert", {i64}, program) !=
              genericMethodLinkName(box, {pairIL}, "Convert", {str}, program),
          "nested encoded arguments distinct");
    StructDef boxes;
    boxes.name = "Boxes";
    boxes.namespaceName = "M";
    check(genericMethodLinkName(box, {i32}, "Convert", {i64}, program) !=
              genericMethodLinkName(boxes, {i32}, "Convert", {i64}, program),
          "similar owner names distinct");
    StructDef playerOtherNamespace;
    playerOtherNamespace.name = "Player";
    playerOtherNamespace.namespaceName = "N";
    check(genericMethodLinkName(player, {}, "Describe", {i64}, program) !=
              genericMethodLinkName(playerOtherNamespace, {}, "Describe", {i64}, program),
          "same owner method args in different namespace distinct");
    check(genericMethodLinkName(box, {i32}, "Convert", {i64}, program) !=
              genericMethodLinkName(player, {}, "Describe", {i64}, program) + "x",
          "owner generic segment avoids accidental prefix equality");

    EnumDef option;
    option.name = "Option";
    option.namespaceName = "M";
    check(genericEnumMethodLinkName(option, {i32}, "Map", {i64}, program) ==
              "M.Option$g1$I$Map$mg1$L",
          "generic enum owner own-args link name format");
    check(genericEnumMethodLinkName(option, {i32}, "Get", {}, program) ==
              "M.Option$g1$I$Get",
          "generic enum owner no-own-args link name unchanged");
    EnumDef color;
    color.name = "Color";
    color.namespaceName = "M";
    check(genericEnumMethodLinkName(color, {}, "Label", {str}, program) ==
              "M.Color$Label$mg1$S",
          "concrete enum own-args link name format");
    check(genericEnumMethodLinkName(option, {i32}, "Map", {i64}, program) !=
              genericMethodLinkName(box, {i32}, "Map", {i64}, program),
          "enum and struct owner links distinct for distinct names");
}

void testCodegenReachabilityAndAbi() {
    const std::string cleanSource = R"(
namespace GenCode;
using std;

public struct Pair<A, B> { public A First; public B Second; }
public struct Box<T> {
    public T Value;
    public T Get() => Value;
    public U Convert<U>(U seed) => seed;
    public Pair<T, U> PairWith<U>(U other) => Pair::<T, U>(Value, other);
    public i32 Main<U>(U tag) => 7;
    public U UnusedMethod<U>(U seed) => seed;
}
public struct Player {
    public i32 Score;
    public U Describe<U>(U value) => value;
    public i32 Main<U>(U tag) => 9;
    public U UnusedConcrete<U>(U value) => value;
}
public enum Option<T> {
    None, Some(T),
    public Option<U> Map<U>(U value) => match (this) {
        Option.None => Option::<U>.None,
        Option.Some(v) => Option::<U>.Some(value),
    };
    public T UnwrapOr(T fallback) => match (this) {
        Option.None => fallback,
        Option.Some(v) => v,
    };
    public U UnusedEnum<U>(U value) => value;
}
public enum Color {
    Red, Blue,
    public str Label<U>(U tag) => "color";
    public str UnusedColor<U>(U tag) => "unused";
}
private i32 Dead(i32 seed) {
    Player p = Player(1);
    i64 described = p.Describe::<i64>(seed as i64);
    return described as i32;
}
export i32 GenericMethodApi(i32 start) {
    mut Box<i32> b = Box::<i32>(start);
    i32 converted = b.Convert::<i32>(start + 1);
    Pair<i32, str> p = b.PairWith("api");
    Player player = Player(start);
    i64 described = player.Describe::<i64>(7 as i64);
    Option<i32> o = Option::<i32>.Some(converted);
    Option<str> mapped = o.Map("mapped");
    str mappedValue = mapped.UnwrapOr("fallback");
    Color c = Color.Blue;
    str label = c.Label::<i64>(3 as i64);
    if (mappedValue != "mapped" || label != "color") { return 0; }
    mut i32 sum = converted + (described as i32);
    if (p.Second != "api") { sum = -1; }
    return sum;
}
public i32 Main() {
    mut Box<i32> b = Box::<i32>(10);
    Player p = Player(2);
    Option<i32> o = Option::<i32>.Some(3);
    Color c = Color.Red;
    i32 converted = b.Convert(4);
    str described = p.Describe::<str>("x");
    i32 value = converted + b.Get() + (described == "x" ? 1 : 0);
    Pair<i32, str> pair = b.PairWith("main");
    Option<str> mapped = o.Map("m");
    str text = mapped.UnwrapOr("z");
    str label = c.Label::<i32>(1);
    i32 methodMain = b.Main(0) + p.Main(0);
    return value + pair.First + Str.Length(text) + Str.Length(label) + methodMain;
}
)";
    Diagnostics diags;
    Program program = analyze(cleanSource, diags);
    check(!diags.hasErrors(), "codegen generic method source analyzes cleanly");
    if (diags.hasErrors()) {
        printErrors(diags);
        return;
    }
    const StructDef* boxI = concreteStruct(program, "Box", {"i32"});
    const StructDef* player = nullptr;
    const EnumDef* optI = concreteEnum(program, "Option", {"i32"});
    for (const auto& up : program.structs) {
        if (up && up->name == "Player" && up->templateOrigin < 0) player = up.get();
    }
    check(boxI && player && optI, "codegen concrete method owners present");
    if (!(boxI && player && optI)) return;
    const Function* boxConvert = methodClone(program, boxI->id, "Convert", {"i32"});
    const Function* boxPair = methodClone(program, boxI->id, "PairWith", {"str"});
    const Function* boxMain = methodClone(program, boxI->id, "Main", {"i32"});
    const Function* playerDescribeI = methodClone(program, player->id, "Describe", {"i64"});
    const Function* playerDescribeS = methodClone(program, player->id, "Describe", {"str"});
    const Function* playerMain = methodClone(program, player->id, "Main", {"i32"});
    const Function* optionMap = methodClone(program, optI->id, "Map", {"str"});
    const Function* colorLabel = nullptr;
    const EnumDef* color = nullptr;
    for (const auto& up : program.enums) {
        if (up && up->name == "Color" && up->templateOrigin < 0) color = up.get();
    }
    if (color) colorLabel = methodClone(program, color->id, "Label", {"i64"});
    check(boxConvert && boxPair && boxMain && playerDescribeI && playerDescribeS &&
              playerMain && optionMap && colorLabel,
          "reachable generic method clones present");
    if (!(boxConvert && boxPair && boxMain && playerDescribeI && playerDescribeS &&
          playerMain && optionMap && colorLabel)) {
        return;
    }
    check(boxMain->isMethod && !boxMain->isExport && !boxMain->isExternal() &&
              boxMain->linkName() == "GenCode.Box$g1$I$Main$mg1$I",
          "generic method named Main is internal with own-args link name");
    const Function* freeMain = findFree(program, "Main");
    check(freeMain && !freeMain->isMethod && freeMain->linkName() == "GenCode.Main",
          "free Main remains entry point candidate");
    check(functionByLinkName(program, "GenCode.Box$g1$I$Convert$mg1$I") == boxConvert &&
              functionByLinkName(program, "GenCode.Box$g1$I$PairWith$mg1$S") == boxPair &&
              functionByLinkName(program, "GenCode.Player$Describe$mg1$L") == playerDescribeI &&
              functionByLinkName(program, "GenCode.Player$Describe$mg1$S") == playerDescribeS &&
              functionByLinkName(program, "GenCode.Option$g1$I$Map$mg1$S") == optionMap &&
              functionByLinkName(program, "GenCode.Color$Label$mg1$L") == colorLabel,
          "generic method own-argument link names resolve to reachable clones");
    check(methodClone(program, boxI->id, "UnusedMethod", {"i32"}) == nullptr &&
              methodClone(program, player->id, "UnusedConcrete", {"i32"}) == nullptr &&
              methodClone(program, optI->id, "UnusedEnum", {"i32"}) == nullptr &&
              methodClone(program, color ? color->id : -1, "UnusedColor", {"i32"}) == nullptr,
          "unused generic methods produce no clones");
    const Function* dead = nullptr;
    for (const auto& up : program.functions) {
        if (up && !up->isMethod && up->name == "Dead") dead = up.get();
    }
    check(dead != nullptr, "unreachable helper function exists before codegen");

    std::set<std::string> allLinkNames;
    bool duplicateLinks = false;
    for (const auto& up : program.functions) {
        if (!up || up->linkName().empty()) continue;
        if (!allLinkNames.insert(up->linkName()).second) duplicateLinks = true;
        check(up->typeParams.size() != 0 || up->name.find("Unused") == std::string::npos,
              "unused generic method clone has no link in program");
    }
    check(!duplicateLinks, "program function link names are unique");

    for (const Target target : {Target::LinuxX64, Target::WindowsX64}) {
        const std::string targetName = target == Target::LinuxX64 ? "linux" : "windows";
        std::vector<std::string> exports;
        const std::set<std::string> symbols =
            codegenSymbols(program, target, false, targetName + " generic method executable",
                           &exports);
        check(exports.empty(), targetName + " executable exports nothing");
        check(symbols.count("GenCode.Main") == 1, targetName + " free Main emitted");
        check(symbols.count("GenCode.Box$g1$I$Convert$mg1$I") == 1,
              targetName + " reachable generic Box method symbol emitted");
        check(symbols.count("GenCode.Box$g1$I$PairWith$mg1$S") == 1,
              targetName + " reachable generic Box pair method symbol emitted");
        check(symbols.count("GenCode.Player$Describe$mg1$S") == 1 &&
                  symbols.count("GenCode.Player$Describe$mg1$L") == 0,
              targetName + " executable concrete owner specialization reachability");
        check(symbols.count("GenCode.Option$g1$I$Map$mg1$S") == 1,
              targetName + " reachable generic enum method symbol emitted");
        check(symbols.count("GenCode.Color$Label$mg1$I") == 1 &&
                  symbols.count("GenCode.Color$Label$mg1$L") == 0,
              targetName + " executable concrete enum specialization reachability");
        check(symbols.count("GenCode.Box$g1$I$Main$mg1$I") == 1 &&
                  symbols.count("GenCode.Player$Main$mg1$I") == 1,
              targetName + " methods named Main emitted as internal symbols");
        check(symbols.count("GenCode.Dead") == 0,
              targetName + " unreachable free helper not emitted");
        check(symbols.count("GenCode.Box$g1$I$UnusedMethod$mg1$I") == 0 &&
                  symbols.count("GenCode.Player$UnusedConcrete$mg1$I") == 0 &&
                  symbols.count("GenCode.Option$g1$I$UnusedEnum$mg1$I") == 0 &&
                  symbols.count("GenCode.Color$UnusedColor$mg1$I") == 0,
              targetName + " unused generic methods/specializations absent");
        for (const auto& name : symbols) {
            check(name.find("Unused") == std::string::npos,
                  targetName + " no unused generic method symbol: " + name);
        }

        std::vector<std::string> sharedExports;
        const std::set<std::string> sharedSymbols =
            codegenSymbols(program, target, true, targetName + " generic method shared",
                           &sharedExports);
        check(sharedExports.size() == 1 && sharedExports.front() == "GenericMethodApi",
              targetName + " shared export surface is only plain GenericMethodApi");
        check(sharedSymbols.count("GenCode.GenericMethodApi") == 1,
              targetName + " shared wrapper emitted");
        check(sharedSymbols.count("GenCode.Box$g1$I$Convert$mg1$I") == 1 &&
                  sharedSymbols.count("GenCode.Box$g1$I$PairWith$mg1$S") == 1 &&
                  sharedSymbols.count("GenCode.Player$Describe$mg1$L") == 1 &&
                  sharedSymbols.count("GenCode.Option$g1$I$Map$mg1$S") == 1 &&
                  sharedSymbols.count("GenCode.Color$Label$mg1$L") == 1 &&
                  sharedSymbols.count("GenCode.Player$Describe$mg1$S") == 0 &&
                  sharedSymbols.count("GenCode.Color$Label$mg1$I") == 0,
              targetName + " shared wrapper reachable generic method symbols emitted");
        check(sharedSymbols.count("GenCode.Main") == 0,
              targetName + " shared build omits free Main");
        check(sharedSymbols.count("GenCode.Box$g1$I$UnusedMethod$mg1$I") == 0 &&
                  sharedSymbols.count("GenCode.Player$UnusedConcrete$mg1$I") == 0 &&
                  sharedSymbols.count("GenCode.Option$g1$I$UnusedEnum$mg1$I") == 0 &&
                  sharedSymbols.count("GenCode.Color$UnusedColor$mg1$I") == 0,
              targetName + " shared unused generic methods absent");
        for (const auto& name : sharedExports) {
            check(name.find("$mg") == std::string::npos,
                  targetName + " shared export has no generic method suffix: " + name);
        }
    }

    const std::string abiSource = R"(
namespace GenAbi;
using std;
public struct Pair16 { public i64 A; public i64 B; }
public struct PairPlain { public i64 A; public i64 B; }
public struct Triple24 {
    public i64 X;
    public i64 Y;
    public i64 Z;
    public Triple24 Shift<U>(i64 d, U tag) => Triple24(X + d, Y + d, Z + d);
}
public struct TriplePlain { public i64 X; public i64 Y; public i64 Z; }
public struct Pair16WithMethods {
    public i64 A;
    public i64 B;
    public Pair16WithMethods Mix<U>(Pair16WithMethods other, U tag) =>
        Pair16WithMethods(A + other.A, B + other.B);
}
public enum E24 {
    A(i64, i64), B,
    public E24 Pass<U>(U tag) => this;
}
public enum E24Plain { A(i64, i64), B }
public i32 Main() => 0;
)";
    Diagnostics abiDiags;
    Program abiProgram = analyze(abiSource, abiDiags);
    check(!abiDiags.hasErrors(), "generic method layout/ABI source analyzes cleanly");
    if (abiDiags.hasErrors()) {
        printErrors(abiDiags);
        return;
    }
    const StructDef* pair16 = nullptr;
    const StructDef* pair16Methods = nullptr;
    const StructDef* triple24 = nullptr;
    const StructDef* triplePlain = nullptr;
    for (const auto& up : abiProgram.structs) {
        if (!up) continue;
        if (up->name == "Pair16") pair16 = up.get();
        if (up->name == "Pair16WithMethods") pair16Methods = up.get();
        if (up->name == "Triple24") triple24 = up.get();
        if (up->name == "TriplePlain") triplePlain = up.get();
    }
    const EnumDef* e24 = nullptr;
    const EnumDef* e24Plain = nullptr;
    for (const auto& up : abiProgram.enums) {
        if (!up) continue;
        if (up->name == "E24") e24 = up.get();
        if (up->name == "E24Plain") e24Plain = up.get();
    }
    check(pair16 && pair16Methods && triple24 && triplePlain && e24 && e24Plain,
          "layout/ABI structs and payload enums present");
    if (!(pair16 && pair16Methods && triple24 && triplePlain && e24 && e24Plain)) return;
    checkEq(pair16Methods->size, pair16->size, "methods do not change struct size");
    checkEq(pair16Methods->align, pair16->align, "methods do not change struct align");
    checkEq(triple24->size, triplePlain->size, "Triple24 size unchanged");
    checkEq(triple24->align, triplePlain->align, "Triple24 align unchanged");
    checkEq(static_cast<std::uint64_t>(e24->size),
            static_cast<std::uint64_t>(e24Plain->size),
            "payload enum with generic method keeps size");
    checkEq(static_cast<std::uint64_t>(e24->align),
            static_cast<std::uint64_t>(e24Plain->align),
            "payload enum with generic method keeps align");
    checkEq(static_cast<std::uint64_t>(e24->payloadSize),
            static_cast<std::uint64_t>(e24Plain->payloadSize),
            "payload enum with generic method keeps payload size");
    checkEq(static_cast<std::uint64_t>(e24->payloadOffset),
            static_cast<std::uint64_t>(e24Plain->payloadOffset),
            "payload enum with generic method keeps payload offset");
    if (!e24->variants.empty() && !e24Plain->variants.empty()) {
        checkEq(e24->variants[0].payloadOffsets.size(),
                e24Plain->variants[0].payloadOffsets.size(),
                "payload enum method variant payload offset count");
        for (std::size_t i = 0; i < e24->variants[0].payloadOffsets.size() &&
                               i < e24Plain->variants[0].payloadOffsets.size();
             ++i) {
            checkEq(e24->variants[0].payloadOffsets[i],
                    e24Plain->variants[0].payloadOffsets[i],
                    "payload enum method payload offset " + std::to_string(i));
        }
        checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(e24->variants[0].value)),
                static_cast<std::uint64_t>(static_cast<std::uint32_t>(e24Plain->variants[0].value)),
                "payload enum method discriminant unchanged");
    }
    checkSysV(abi::classifySysV(*pair16Methods, abiProgram), "Pair16 with generic method SysV",
              16, false, {abi::SysVClass::Integer, abi::SysVClass::Integer}, 2, 0);
    const auto plainPairSysV = abi::classifySysV(*pair16, abiProgram);
    const auto methodPairSysV = abi::classifySysV(*pair16Methods, abiProgram);
    check(plainPairSysV.size == methodPairSysV.size &&
              plainPairSysV.memory == methodPairSysV.memory &&
              plainPairSysV.integerCount == methodPairSysV.integerCount &&
              plainPairSysV.sseCount == methodPairSysV.sseCount,
          "generic method owner keeps identical SysV classification");
    checkWindows(abi::classifyWindows(*pair16Methods, abiProgram),
                 "Pair16 with generic method Windows", 16, false, true, true);
    const auto plainPairWindows = abi::classifyWindows(*pair16, abiProgram);
    const auto methodPairWindows = abi::classifyWindows(*pair16Methods, abiProgram);
    check(plainPairWindows.direct == methodPairWindows.direct &&
              plainPairWindows.byReference == methodPairWindows.byReference &&
              plainPairWindows.sret == methodPairWindows.sret,
          "generic method owner keeps identical Windows classification");
    checkSysV(abi::classifySysV(*triple24, abiProgram), "Triple24 with generic method SysV",
              24, true, {}, 0, 0);
    checkWindows(abi::classifyWindows(*triple24, abiProgram),
                 "Triple24 with generic method Windows", 24, false, true, true);
    checkSysV(abi::classifySysVAggregate(concreteEnumType(*e24), abiProgram),
              "payload enum with generic method SysV", 24, true, {}, 0, 0);
    checkWindows(abi::classifyWindowsAggregate(concreteEnumType(*e24), abiProgram),
                 "payload enum with generic method Windows", 24, false, true, true);
}

void testInterfaceGenericMethodEngine() {
    expectCode("impl own parameter builtin",
               "namespace IfBad; public interface I { i32 F<U>(U x); } "
               "public struct S { public i32 x; } "
               "impl I for S { i32 F<i32>(i32 x) => 1; } public i32 Main() => 0;",
               "E0501");
    expectCode("impl own parameter shadows owner type",
               "namespace IfBad; public interface I { i32 F<U>(U x); } "
               "public struct S { public i32 x; } "
               "impl I for S { i32 F<S>(S x) => 1; } public i32 Main() => 0;",
               "E0501");
    expectClean("generic interface contract alpha normalization",
                "namespace IfOk; public interface I { i32 F<A>(A x); } "
                "public struct S { public i32 x; } "
                "impl I for S { i32 F<B>(B x) => 1; } public i32 Main() => 0;");
    expectCode("generic interface contract return mismatch",
               "namespace IfBad; public interface I { i32 F<A>(A x); } "
               "public struct S { public i32 x; } "
               "impl I for S { i64 F<B>(B x) => 1; } public i32 Main() => 0;",
               "E0229");
    expectCode("generic interface contract required non-generic override",
               "namespace IfBad; public interface I { i32 F<U>(U x); } "
               "public struct S { public i32 x; } "
               "impl I for S { i32 F(i32 x) => 1; } public i32 Main() => 0;",
               "E0229");
    expectCode("generic interface contract non-generic default generic override",
               "namespace IfBad; public interface I { i32 F() => 0; } "
               "public struct S { public i32 x; } "
               "impl I for S { i32 F<U>() => 1; } public i32 Main() => 0;",
               "E0229");
    expectCode("generic interface contract stricter bounds",
               "namespace IfBad; public interface Base { i32 B(); } "
               "public interface Sub : Base { i32 S(); } "
               "public interface I { i32 F<U: Base>(U x) => 0; } "
               "public struct T { public i32 x; } "
               "impl Base for T { i32 B() => 1; } impl Sub for T { i32 S() => 2; } "
               "impl I for T { i32 F<U: Sub>(U x) => 1; } public i32 Main() => 0;",
               "E0229");
    expectClean("non-generic override of generic default",
                "namespace IfOk; public interface I { i32 F<U>(U x) => 0; } "
                "public struct S { public i32 x; } "
                "impl I for S { i32 F(i32 x) => this.x + x; } "
                "public i32 Main() { S s = S(1); return s.F(2) + s.F::<i32>(3); }");
    expectCode("explicit partial generic interface method type args",
               "namespace IfBad; public interface I { i32 F<A, B>(A a, B b); } "
               "public struct S { public i32 x; } "
               "impl I for S { i32 F<A, B>(A a, B b) => 0; } "
               "public i32 Main() { S s = S(1); return s.F::<i32>(1, 2); }",
               "E0502");
    expectCode("unexpected generic interface method type args",
               "namespace IfBad; public interface I { i32 F(); } "
               "public struct S { public i32 x; } "
               "impl I for S { i32 F() => 1; } "
               "public i32 Main() { S s = S(1); return s.F::<i32>(); }",
               "E0502");
    expectCode("explicit void generic interface method type arg",
               "namespace IfBad; public interface I { i32 F<U>(U x) => 0; } "
               "public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(1); return s.F::<void>(1); }",
               "E0503");
    expectCode("explicit buffer generic interface method type arg",
               "namespace IfBad; public interface I { i32 F<U>(i32 x) => 0; } "
               "public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(1); return s.F::<buffer>(1); }",
               "E0503");
    expectCode("inferred generic interface method parameter unbound",
               "namespace IfBad; public interface I { i32 F<U>(i32 x) => 0; } "
               "public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(1); return s.F(1); }",
               "E0504");
    expectCode("inferred generic interface method parameter conflict",
               "namespace IfBad; public interface I { i32 F<U>(U a, U b) => 0; } "
               "public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(1); return s.F(1, 2 as i64); }",
               "E0505");
    expectCode("growing recursion in generic interface default",
               "namespace IfBad; public struct Box<T> { public T V; } "
               "public interface I { i32 Loop<U>(U x) => this.Loop::<Box<U>>(Box::<U>(x)); } "
               "public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(1); return s.Loop(1); }",
               "E0506");
    expectCode("growing recursion in generic interface impl override",
               "namespace IfBad; public struct Box<T> { public T V; } "
               "public interface I { i32 Loop<U>(U x); } public struct S { public i32 x; } "
               "impl I for S { i32 Loop<U>(U x) => this.Loop::<Box<U>>(Box::<U>(x)); } "
               "public i32 Main() { S s = S(1); return s.Loop(1); }",
               "E0506");
    expectCode("generic interface own bound obligation missing default",
               "namespace IfBad; public interface Named { i32 Score(); } "
               "public interface I { i32 F<U: Named>(U x) => 1; } "
               "public struct S { public i32 x; } public struct Bad { public i32 x; } "
               "impl I for S {} public i32 Main() { S s = S(1); Bad b = Bad(2); return s.F(b); }",
               "E0230");
    expectCode("generic interface own bound obligation missing impl override",
               "namespace IfBad; public interface Named { i32 Score(); } "
               "public interface I { i32 F<U: Named>(U x); } "
               "public struct S { public i32 x; } public struct Bad { public i32 x; } "
               "impl I for S { i32 F<U: Named>(U x) => 1; } "
               "public i32 Main() { S s = S(1); Bad b = Bad(2); return s.F(b); }",
               "E0230");
    expectCode("generic interface bounded own parameter ambiguity",
               "namespace IfBad; public interface Named { i32 Score(); } "
               "public interface Other { i32 Score(); } "
               "public interface I { i32 F<U: Named + Other>(in U v) => v.Score(); } "
               "public struct S { public i32 x; } "
               "impl Named for S { i32 Score() => 1; } impl Other for S { i32 Score() => 2; } "
               "impl I for S {} public i32 Main() { S s = S(1); return s.F(in s); }",
               "E0231");

    const std::string source = R"(
namespace IfEngine;
public interface Named { i32 Score(); }
public interface Other { i32 Score(); }
public interface Calc {
    i32 Zero<U>(U x) => 1;
    i32 Twice<U>(U x) => 2;
    i32 Pick<U>(U x);
    i32 Rec<U>(U x) => x == 0 ? 0 : this.Rec::<U>(x - 1);
    i32 MutualA<U>(U x) => x == 0 ? 0 : this.MutualB::<U>(x - 1);
    i32 MutualB<U>(U x) => x == 0 ? 1 : this.MutualA::<U>(x - 1);
    i32 Bounded<U: Named>(in U v) => v.Score();
    i32 Multi<U: Named + Other>(in U v) => Named.Score(v) + Other.Score(v);
    i32 Helper<U>(U x) => 5;
    i32 Unused<U>(U x) => 6;
    mut i32 Mutate<U>(U x);
    i32 DefaultSelf<U>(U x) => this.Twice::<U>(x);
}
public struct Host { public i32 x; }
impl Calc for Host {
    i32 Pick<U>(U x) => this.x;
    i32 Helper<U>(U x) => this.x + 1;
    mut i32 Mutate<U>(U x) { this.x += 1; return this.x; }
}
public interface Required { i32 Mix<U: Named>(in U v); }
impl Required for Host { i32 Mix<U: Named>(in U v) => v.Score(); }
public struct Player { public i32 score; public i32 Score() => 9999; }
impl Named for Player { i32 Score() => this.score; }
impl Other for Player { i32 Score() => this.score + 100; }
public interface Disambig { i32 Choose<U: Named + Other>(in U v) => Named.Score(v); }
impl Disambig for Host {}
public i32 MixTest<T: Required>(in T t, in Player p) => t.Mix(in p);
public i32 UseBound<T: Calc>(in T t, in Player p) => t.Bounded(in p);
public i32 Main() {
    mut Host h = Host(10);
    Player p = Player(40);
    return h.Zero::<i32>(1) + h.Zero::<str>("a") + h.Twice(1) + h.Pick(2) +
        h.Rec(2) + h.MutualA(2) + h.Bounded(in p) + h.Multi(in p) + h.Helper(3) +
        h.Mutate(1) + h.DefaultSelf(2) + MixTest(h, in p) + Disambig.Choose(h, in p) +
        UseBound(h, in p);
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "interface generic method engine source analyzes cleanly");
    if (diags.hasErrors()) {
        printErrors(diags);
        return;
    }
    const StructDef* host = nullptr;
    const StructDef* player = nullptr;
    for (const auto& up : program.structs) {
        if (!up) continue;
        if (up->name == "Host" && up->templateOrigin < 0) host = up.get();
        if (up->name == "Player" && up->templateOrigin < 0) player = up.get();
    }
    check(host && player, "interface generic engine hosts present");
    if (!(host && player)) return;
    const Type hostType = concreteStructType(*host);
    const Type playerType = concreteStructType(*player);
    auto findClone = [&](const std::string& owner, const std::string& method,
                         std::initializer_list<std::string_view> args) -> const Function* {
        for (const auto& up : program.functions) {
            if (up && up->isMethod && up->ownerName == owner && up->name == method &&
                argsMatch(up->methodTypeArgs, args)) {
                return up.get();
            }
        }
        return nullptr;
    };
    const Function* zeroI = findClone("Host", "Zero", {"i32"});
    const Function* zeroS = findClone("Host", "Zero", {"str"});
    const Function* twice = findClone("Host", "Twice", {"i32"});
    const Function* pick = findClone("Host", "Pick", {"i32"});
    const Function* helper = findClone("Host", "Helper", {"i32"});
    const Function* rec = findClone("Host", "Rec", {"i32"});
    const Function* mutualA = findClone("Host", "MutualA", {"i32"});
    const Function* mutualB = findClone("Host", "MutualB", {"i32"});
    const Function* bounded = findClone("Host", "Bounded", {"Player"});
    const Function* multi = findClone("Host", "Multi", {"Player"});
    const Function* mutate = findClone("Host", "Mutate", {"i32"});
    const Function* defaultSelf = findClone("Host", "DefaultSelf", {"i32"});
    const Function* mix = findClone("Host", "Mix", {"Player"});
    const Function* disambig = findClone("Host", "Choose", {"Player"});
    check(zeroI && zeroS && twice && pick && helper && rec && mutualA && mutualB && bounded &&
              multi && mutate && defaultSelf && mix && disambig,
          "interface generic method specializations created lazily");
    if (!(zeroI && zeroS && twice && pick && helper && rec && mutualA && mutualB && bounded &&
          multi && mutate && defaultSelf && mix && disambig)) {
        return;
    }
    check(findClone("Host", "Unused", {"i32"}) == nullptr,
          "unused generic interface default has no clone");
    check(zeroI->linkName() != zeroS->linkName() &&
              zeroI->linkName() ==
                  interfaceImplLinkName(hostType, "IfEngine.Calc", "Zero", {Type::I32}, program) &&
              zeroS->linkName() ==
                  interfaceImplLinkName(hostType, "IfEngine.Calc", "Zero", {Type::Str}, program),
          "distinct inferred type arguments get distinct interface specialization links");
    check(twice->linkName() ==
              interfaceImplLinkName(hostType, "IfEngine.Calc", "Twice", {Type::I32}, program) &&
              mutate->linkName() ==
                  interfaceImplLinkName(hostType, "IfEngine.Calc", "Mutate", {Type::I32}, program) &&
              mix->linkName() ==
                  interfaceImplLinkName(hostType, "IfEngine.Required", "Mix", {playerType}, program),
          "generic interface specialization link names resolve deterministically");
    check(mutate->mutatesReceiver && mutate->params[0].mode == Mode::Ref &&
              !mutate->isExport && mutate->isMethod && mutate->methodKind == MethodKind::InterfaceImpl,
          "mut generic interface impl clone keeps metadata");
    check(twice->methodKind == MethodKind::SynthesizedDefault &&
              twice->resolvedInterfaceName == "IfEngine.Calc" &&
              twice->interfaceId >= 0 && twice->implId >= 0 && !twice->implKey.empty() &&
              twice->ownerId == host->id && twice->ownerName == "Host" &&
              twice->params[0].type == hostType &&
              twice->params[0].mode == Mode::In && twice->methodTypeArgs.size() == 1 &&
              twice->methodTypeArgs[0] == Type::I32 && twice->params.size() == 2 &&
              twice->params[1].type == Type::I32,
          "generic interface default clone metadata and substituted signature");
    check(bounded->params[1].type == playerType && bounded->params[1].mode == Mode::In &&
              multi->params[1].type == playerType,
          "generic interface default clone substitutes concrete player types");
    auto cloneCount = [&](const std::string& method) {
        int count = 0;
        for (const auto& up : program.functions) {
            if (up && up->isMethod && up->ownerName == "Host" && up->name == method &&
                !up->methodTypeArgs.empty()) {
                ++count;
            }
        }
        return count;
    };
    checkEq(cloneCount("Zero"), 2, "two distinct Zero specializations");
    checkEq(cloneCount("Twice"), 1, "Twice specialization shared by default self call");
    checkEq(cloneCount("Unused"), 0, "Unused specialization absent");
    const std::vector<int> recCalls = callSymbolsNamed(rec, "Rec");
    checkEq(recCalls.size(), 1, "same-key default recursion call count");
    if (!recCalls.empty()) {
        check(recCalls[0] == functionIndex(program, rec), "same-key default recursion reuses clone");
    }
    const std::vector<int> aCalls = callSymbolsNamed(mutualA, "MutualB");
    const std::vector<int> bCalls = callSymbolsNamed(mutualB, "MutualA");
    check(aCalls.size() == 1 && bCalls.size() == 1 &&
              aCalls[0] == functionIndex(program, mutualB) &&
              bCalls[0] == functionIndex(program, mutualA),
          "mutual generic interface default recursion reuses both clones");
    const std::vector<int> selfCalls = callSymbolsNamed(defaultSelf, "Twice");
    check(selfCalls.size() == 1 && selfCalls[0] == functionIndex(program, twice),
          "generic default self call reuses cached Twice specialization");
    const Function* namedPlayer = nullptr;
    const Function* otherPlayer = nullptr;
    for (const auto& up : program.functions) {
        if (!up || !up->isMethod || up->methodKind != MethodKind::InterfaceImpl) continue;
        if (up->ownerName == "Player" && up->interfaceName == "Named") namedPlayer = up.get();
        if (up->ownerName == "Player" && up->interfaceName == "Other") otherPlayer = up.get();
    }
    check(namedPlayer && otherPlayer, "bound target impls present");
    if (namedPlayer && otherPlayer) {
        const Function* inherentPlayer = nullptr;
        for (const auto& up : program.functions) {
            if (up && up->isMethod && !up->isInterfaceMethod() && up->ownerName == "Player" &&
                up->name == "Score") {
                inherentPlayer = up.get();
            }
        }
        const std::vector<int> boundedScores = callSymbolsNamed(bounded, "Score");
        check(boundedScores.size() == 1 &&
                  boundedScores[0] == functionIndex(program, namedPlayer) &&
                  (!inherentPlayer || boundedScores[0] != functionIndex(program, inherentPlayer)),
              "generic interface default bound dispatch ignores inherent Score");
        const std::vector<int> multiScores = callSymbolsNamed(multi, "Score");
        checkEq(multiScores.size(), 2, "multi-bound default makes two Score calls");
        if (multiScores.size() == 2) {
            check(multiScores[0] == functionIndex(program, namedPlayer) &&
                      multiScores[1] == functionIndex(program, otherPlayer),
                  "multi-bound default dispatches each declared interface");
        }
        const std::vector<int> mixScores = callSymbolsNamed(mix, "Score");
        check(mixScores.size() == 1 &&
                  mixScores[0] == functionIndex(program, namedPlayer),
              "generic impl override bound dispatch uses Named impl");
        const std::vector<int> disambigScores = callSymbolsNamed(disambig, "Score");
        check(disambigScores.size() == 1 &&
                  disambigScores[0] == functionIndex(program, namedPlayer),
              "generic default UFCS bound dispatch uses declared interface");
        const Function* useBound = nullptr;
        for (const auto& up : program.functions) {
            if (up && !up->isMethod && up->name == "UseBound" && !up->typeArgs.empty()) {
                useBound = up.get();
                break;
            }
        }
        check(useBound != nullptr, "bounded generic function specialization present");
        if (useBound) {
            const std::vector<int> calls = callSymbolsNamed(useBound, "Bounded");
            check(calls.size() == 1 && calls[0] == functionIndex(program, bounded),
                  "bounded generic function dispatches to cached interface default specialization");
        }
    }

    const InterfaceDef* calc = nullptr;
    const ImplDef* requiredImpl = nullptr;
    for (const auto& up : program.interfaces) {
        if (up && up->name == "Calc") calc = up.get();
    }
    for (const auto& up : program.impls) {
        if (up && up->interfaceName == "Required" && up->targetName == "Host") {
            requiredImpl = up.get();
        }
    }
    check(calc && requiredImpl, "interface and impl templates present");
    if (calc && requiredImpl) {
        const Function* boundedTmpl = nullptr;
        for (const auto& method : calc->methods) {
            if (method && method->name == "Bounded") boundedTmpl = method.get();
        }
        const Function* mixTmpl = nullptr;
        for (const auto& method : requiredImpl->methods) {
            if (method && method->name == "Mix") mixTmpl = method.get();
        }
        check(boundedTmpl && boundedTmpl->typeParams.size() == 1 &&
                  boundedTmpl->typeParams[0].name == "U" &&
                  boundedTmpl->typeParams[0].bounds.size() == 1 &&
                  boundedTmpl->typeParams[0].bounds[0].resolvedName == "IfEngine.Named" &&
                  boundedTmpl->typeParams[0].bounds[0].interfaceId >= 0 &&
                  boundedTmpl->params.size() == 2 &&
                  boundedTmpl->params[0].type == Type::typeParam("Self") &&
                  boundedTmpl->params[0].mode == Mode::In &&
                  boundedTmpl->params[1].type == Type::typeParam("U") &&
                  boundedTmpl->params[1].mode == Mode::In,
              "interface generic method template retains own bounds and Self receiver");
        check(mixTmpl && mixTmpl->typeParams.size() == 1 &&
                  mixTmpl->typeParams[0].name == "U" &&
                  mixTmpl->typeParams[0].bounds.size() == 1 &&
                  mixTmpl->params.size() == 2 &&
                  mixTmpl->params[0].type == hostType &&
                  mixTmpl->params[1].type == Type::typeParam("U") &&
                  mixTmpl->params[1].mode == Mode::In,
              "impl generic method template retains own bounds and concrete receiver");
    }

    check(methodTypeArgsMangle({}, program).empty() &&
              methodTypeArgsMangle({Type::I32}, program) == "$mg1$I" &&
              methodTypeArgsMangle({Type::I32, Type::Str}, program) == "$mg2$IS",
          "method type argument mangler exposed and deterministic");
    check(interfaceImplLinkName(hostType, "IfEngine.Calc", "Twice", {Type::I32}, program) ==
              interfaceImplLinkName(hostType, "IfEngine.Calc", "Twice", program) + "$mg1$I",
          "generic interface impl link appends method args to base link");

    std::set<std::string> linkNames;
    bool duplicate = false;
    for (const auto& up : program.functions) {
        if (!up) continue;
        if (!linkNames.insert(up->linkName()).second) duplicate = true;
    }
    check(!duplicate, "interface generic method link names are unique");
    for (const Target target : {Target::LinuxX64, Target::WindowsX64}) {
        const std::string targetName = target == Target::LinuxX64 ? "linux" : "windows";
        std::vector<std::string> exports;
        const std::set<std::string> symbols =
            codegenSymbols(program, target, false, targetName + " interface generic engine",
                           &exports);
        check(exports.empty(), targetName + " interface generic executable exports nothing");
        check(symbols.count("IfEngine.Main") == 1, targetName + " interface generic Main emitted");
        check(symbols.count(zeroI->linkName()) == 1 &&
                  symbols.count(zeroS->linkName()) == 1 &&
                  symbols.count(twice->linkName()) == 1 &&
                  symbols.count(pick->linkName()) == 1 &&
                  symbols.count(bounded->linkName()) == 1 &&
                  symbols.count(multi->linkName()) == 1 &&
                  symbols.count(mutate->linkName()) == 1,
              targetName + " reachable interface generic specializations emitted once");
        check(symbols.count(interfaceImplLinkName(hostType, "IfEngine.Calc", "Unused",
                                                   {Type::I32}, program)) == 0,
              targetName + " unused interface generic specialization absent");
    }
}

void testInterfaceConstGenericMethodEngine() {
    auto methodNamed = [](const InterfaceDef* def, std::string_view name) -> const Function* {
        if (!def) return nullptr;
        for (const auto& method : def->methods) {
            if (method && method->name == name) return method.get();
        }
        return nullptr;
    };
    const std::string source = R"(
namespace ConstEngine;
public struct Buf<const N: i32> {
    public [i32; N] Data;
    public i32 Len() => N;
}
public struct Box<T> { public T Value; }
public interface Calc {
    i32 Arr<const N: i32>(in [i32; N] a) => N + a[0];
    i32 Odd<const N: i32>(Buf<N * 2 + 1> b);
    i32 Literal<const N: i32>(Buf<N * 2 + 1> b) => N + b.Len();
    i32 Self<const N: i32>(in [i32; N] a) => this.Arr(a) + this.Unused::<N>(0);
    i32 Rec<const N: i32>(i32 x) => x <= 0 ? N : this.Rec::<N>(x - 1) + 1;
    i32 Build<const N: i32>(i32 seed) {
        mut [i32; N] local = [seed; N];
        local[0] += N;
        Buf<N> b = Buf::<N>(local);
        return b.Len() + local[0];
    }
    i32 Unused<const N: i32>(i32 x) => N + x;
    i32 Never<const N: i32>() => N;
    mut i32 Bump<const N: i32>();
}
public struct Host { public i32 x; }
impl Calc for Host {
    i32 Odd<const M: i32>(Buf<M * 2 + 1> b) => M;
    mut i32 Bump<const M: i32>() {
        this.x += M;
        return this.x;
    }
}
public i32 Main() {
    mut Host h = Host(5);
    [i32; 3] arr = [7, 8, 9];
    [i32; 5] five = [1, 2, 3, 4, 5];
    Buf<5> b5 = Buf::<5>(five);
    i32 a = h.Arr(arr);
    i32 b = h.Arr::<3>(arr);
    i32 c = h.Odd::<2>(b5);
    i32 d = h.Literal::<2>(b5);
    i32 e = h.Self(arr);
    i32 f = h.Rec::<3>(2);
    i32 g = h.Build::<3>(4);
    i32 u = h.Unused::<3>(1);
    i32 m = h.Bump::<2>();
    return a + b + c + d + e + f + g + u + m;
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "const interface generic method engine source analyzes cleanly");
    if (diags.hasErrors()) {
        printErrors(diags);
    } else {
        const InterfaceDef* calc = nullptr;
        for (const auto& up : program.interfaces) {
            if (up && up->name == "Calc") calc = up.get();
        }
        check(calc != nullptr, "const generic interface template registered");
        if (calc) {
            const Function* arr = methodNamed(calc, "Arr");
            const Function* odd = methodNamed(calc, "Odd");
            const Function* literal = methodNamed(calc, "Literal");
            check(arr && arr->typeParams.size() == 1 && arr->typeParams[0].isConst &&
                      arr->typeParams[0].name == "N" &&
                      arr->typeParams[0].constType == Type::I32 &&
                      arr->params.size() == 2 && arr->params[1].type.isArray() &&
                      arr->params[1].type.arrayLength == 0 &&
                      arr->params[1].type.arrayLengthExpr &&
                      arr->params[1].type.arrayLengthHasConstParam,
                  "interface Array<const N> template keeps deferred array signature");
            check(odd && odd->typeParams.size() == 1 && odd->typeParams[0].isConst &&
                      odd->params.size() == 2 && odd->params[1].type.typeArgs.size() == 1 &&
                      odd->params[1].type.typeArgs[0].isConstExpr() &&
                      odd->params[1].type.typeArgs[0].constArgHasConstParam,
                  "interface Odd template keeps deferred ConstExpr signature");
            check(literal && literal->typeParams.size() == 1 &&
                      literal->params.size() == 2 &&
                      literal->params[1].type.typeArgs.size() == 1 &&
                      literal->params[1].type.typeArgs[0].isConstExpr() &&
                      literal->params[1].type.typeArgs[0].constArgExpr &&
                      literal->params[1].type.typeArgs[0].constArgExpr->kind ==
                          Expr::Kind::Binary &&
                      literal->params[1].type.typeArgs[0].constArgExpr->op == TokenKind::Plus,
                  "interface Literal template retains expression shape");
        }
        const ImplDef* impl = nullptr;
        for (const auto& up : program.impls) {
            if (up && up->interfaceName == "Calc" && up->targetName == "Host") {
                impl = up.get();
                break;
            }
        }
        check(impl != nullptr, "const generic interface impl template registered");
        if (impl) {
            const Function* implOdd = nullptr;
            const Function* implBump = nullptr;
            for (const auto& method : impl->methods) {
                if (!method) continue;
                if (method->name == "Odd") implOdd = method.get();
                if (method->name == "Bump") implBump = method.get();
            }
            check(implOdd && implOdd->typeParams.size() == 1 &&
                      implOdd->typeParams[0].isConst && implOdd->typeParams[0].name == "M" &&
                      implOdd->params.size() == 2 &&
                      implOdd->params[1].type.typeArgs.size() == 1 &&
                      implOdd->params[1].type.typeArgs[0].isConstExpr() &&
                      implOdd->params[1].type.typeArgs[0].constArgHasConstParam,
                  "impl Odd template keeps renamed deferred ConstExpr signature");
            if (implOdd && implOdd->params.size() == 2 &&
                implOdd->params[1].type.typeArgs.size() == 1 &&
                implOdd->params[1].type.typeArgs[0].constArgExpr) {
                const Expr& expr = *implOdd->params[1].type.typeArgs[0].constArgExpr;
                check(expr.kind == Expr::Kind::Binary && expr.op == TokenKind::Plus &&
                          expr.a && expr.a->kind == Expr::Kind::Binary &&
                          expr.a->op == TokenKind::Star && expr.a->a &&
                          expr.a->a->kind == Expr::Kind::Var && expr.a->a->name == "M" &&
                          expr.b && expr.b->kind == Expr::Kind::IntLit &&
                          expr.b->intValue == 1,
                      "impl Odd template expression uses renamed M");
            }
            check(implBump && implBump->mutatesReceiver && implBump->typeParams.size() == 1 &&
                      implBump->typeParams[0].isConst,
                  "impl Bump retains mut receiver and const parameter");
        }
        const StructDef* host = nullptr;
        for (const auto& up : program.structs) {
            if (up && up->name == "Host" && up->templateOrigin < 0) host = up.get();
        }
        check(host != nullptr, "const generic interface host present");
        if (host) {
            const Type hostType = concreteStructType(*host);
            const StructDef* buf3 = concreteStruct(program, "Buf", {"3"});
            const StructDef* buf5 = concreteStruct(program, "Buf", {"5"});
            const Function* arrClone = methodClone(program, host->id, "Arr", {"3"});
            const Function* oddClone = methodClone(program, host->id, "Odd", {"2"});
            const Function* literalClone = methodClone(program, host->id, "Literal", {"2"});
            const Function* selfClone = methodClone(program, host->id, "Self", {"3"});
            const Function* recClone = methodClone(program, host->id, "Rec", {"3"});
            const Function* buildClone = methodClone(program, host->id, "Build", {"3"});
            const Function* unusedClone = methodClone(program, host->id, "Unused", {"3"});
            const Function* bumpClone = methodClone(program, host->id, "Bump", {"2"});
            const Function* neverClone = methodClone(program, host->id, "Never", {"2"});
            const Function* arr4Clone = methodClone(program, host->id, "Arr", {"4"});
            check(arrClone && oddClone && literalClone && selfClone && recClone && buildClone &&
                      unusedClone && bumpClone && buf3 && buf5 && neverClone == nullptr &&
                      arr4Clone == nullptr,
                  "const generic interface specializations instantiated lazily");
            const std::string arrLink = interfaceImplLinkName(
                hostType, "ConstEngine.Calc", "Arr", {Type::constInt(3)}, program);
            const std::string oddLink = interfaceImplLinkName(
                hostType, "ConstEngine.Calc", "Odd", {Type::constInt(2)}, program);
            check(arrLink ==
                      interfaceImplLinkName(hostType, "ConstEngine.Calc", "Arr", program) +
                          "$mg1$K3:" &&
                      oddLink.ends_with("$mg1$K2:") &&
                      methodTypeArgsMangle({Type::constInt(3)}, program) == "$mg1$K3:" &&
                      methodTypeArgsMangle({Type::constInt(-2)}, program) == "$mg1$K4294967294:",
                  "const generic method arguments use K link encoding");
            if (arrClone) {
                check(arrClone->linkName() == arrLink && arrClone->isMethod &&
                          arrClone->methodKind == MethodKind::SynthesizedDefault &&
                          arrClone->methodTypeArgs.size() == 1 &&
                          arrClone->methodTypeArgs[0] == Type::constInt(3) &&
                          arrClone->typeParams.empty() && arrClone->params.size() == 2 &&
                          arrClone->params[0].type == hostType &&
                          arrClone->params[1].type.isArray() &&
                          arrClone->params[1].type.arrayLength == 3 &&
                          !arrClone->params[1].type.arrayLengthExpr &&
                          !arrClone->params[1].type.arrayLengthHasConstParam,
                      "const default Arr clone keeps concrete signature and metadata");
                const Expr* ret = returnedExpr(arrClone);
                check(ret && ret->kind == Expr::Kind::Binary && ret->op == TokenKind::Plus &&
                          ret->a && ret->a->kind == Expr::Kind::IntLit &&
                          ret->a->intValue == 3 && ret->b && ret->b->kind == Expr::Kind::Index,
                      "const default Arr clone body substitutes N literal");
            }
            checkEq(countMethodClones(program, host->id, "Arr", {"3"}), 1,
                    "inferred and explicit Arr calls share cached clone");
            if (oddClone) {
                check(oddClone->linkName() == oddLink &&
                          oddClone->methodKind == MethodKind::InterfaceImpl &&
                          oddClone->methodTypeArgs.size() == 1 &&
                          oddClone->methodTypeArgs[0] == Type::constInt(2) &&
                          oddClone->params.size() == 2 && buf5 &&
                          oddClone->params[1].type.structId == buf5->id &&
                          oddClone->params[1].type.typeArgs.size() == 1 &&
                          oddClone->params[1].type.typeArgs[0] == Type::constInt(5) &&
                          !oddClone->params[1].type.typeArgs[0].constArgHasConstParam &&
                          !oddClone->params[1].type.typeArgs[0].constArgExpr,
                      "impl Odd clone substitutes concrete Buf<5> signature");
                const Expr* ret = returnedExpr(oddClone);
                check(ret && ret->kind == Expr::Kind::IntLit && ret->intValue == 2,
                      "impl Odd clone body substitutes M literal");
            }
            if (literalClone) {
                check(literalClone->methodKind == MethodKind::SynthesizedDefault &&
                          literalClone->params.size() == 2 && buf5 &&
                          literalClone->params[1].type.structId == buf5->id,
                      "default Literal clone resolves Buf<N * 2 + 1> concrete signature");
            }
            if (selfClone) {
                const std::vector<int> arrCalls = callSymbolsNamed(selfClone, "Arr");
                const std::vector<int> unusedCalls = callSymbolsNamed(selfClone, "Unused");
                check(arrCalls.size() == 1 && arrCalls[0] == functionIndex(program, arrClone),
                      "default-self inferred const call reuses Arr<3> clone");
                check(unusedCalls.size() == 1 && unusedCalls[0] == functionIndex(program, unusedClone),
                      "default-self explicit const call reuses Unused<3> clone");
                const std::vector<const Expr*> unusedExprs = callsNamed(selfClone, "Unused");
                check(unusedExprs.size() == 1 && unusedExprs[0]->hasExplicitTypeArgs &&
                          unusedExprs[0]->typeArgs.size() == 1 &&
                          unusedExprs[0]->typeArgs[0] == Type::constInt(3),
                      "default-self call carries substituted concrete const argument");
            }
            if (recClone) {
                const std::vector<const Expr*> recCalls = callsNamed(recClone, "Rec");
                check(recCalls.size() == 1 && recCalls[0]->symbol == functionIndex(program, recClone) &&
                          recCalls[0]->hasExplicitTypeArgs && recCalls[0]->typeArgs.size() == 1 &&
                          recCalls[0]->typeArgs[0] == Type::constInt(3) &&
                          countMethodClones(program, host->id, "Rec", {"3"}) == 1,
                      "same-value const recursion reuses cached clone");
            }
            if (buildClone && buildClone->body && buf3) {
                const Stmt* localDecl = findDeclStmt(*buildClone->body, "local");
                const Stmt* bufDecl = findDeclStmt(*buildClone->body, "b");
                const Expr* bufConstruct = findConstructInStmt(*buildClone->body, "Buf");
                check(localDecl && localDecl->declaredType.isArray() &&
                          localDecl->declaredType.arrayLength == 3 &&
                          !localDecl->declaredType.arrayLengthExpr &&
                          !localDecl->declaredType.arrayLengthHasConstParam,
                      "default body local array length resolves concrete");
                check(bufDecl && bufDecl->declaredType.structId == buf3->id &&
                          bufConstruct && bufConstruct->kind == Expr::Kind::Construct &&
                          bufConstruct->symbol == buf3->id,
                      "default body local Buf<N> constructor resolves concrete");
            }
            if (bumpClone) {
                check(bumpClone->mutatesReceiver && bumpClone->params[0].mode == Mode::Ref &&
                          bumpClone->linkName() ==
                              interfaceImplLinkName(hostType, "ConstEngine.Calc", "Bump",
                                                    {Type::constInt(2)}, program),
                      "mut generic impl const clone keeps receiver metadata");
            }
            const std::string neverLink = interfaceImplLinkName(
                hostType, "ConstEngine.Calc", "Never", {Type::constInt(2)}, program);
            const std::string arrFourLink = interfaceImplLinkName(
                hostType, "ConstEngine.Calc", "Arr", {Type::constInt(4)}, program);
            check(functionByLinkName(program, neverLink) == nullptr &&
                      functionByLinkName(program, arrFourLink) == nullptr,
                  "unused const interface specializations remain absent");
            for (const Target target : {Target::LinuxX64, Target::WindowsX64}) {
                const std::string targetName = target == Target::LinuxX64 ? "linux" : "windows";
                std::vector<std::string> exports;
                const std::set<std::string> symbols = codegenSymbols(
                    program, target, false, targetName + " const interface engine", &exports);
                check(exports.empty(), targetName + " const interface executable exports nothing");
                check(symbols.count("ConstEngine.Main") == 1,
                      targetName + " const interface Main emitted");
                check(arrClone && symbols.count(arrClone->linkName()) == 1 &&
                          oddClone && symbols.count(oddClone->linkName()) == 1 &&
                          literalClone && symbols.count(literalClone->linkName()) == 1 &&
                          selfClone && symbols.count(selfClone->linkName()) == 1 &&
                          recClone && symbols.count(recClone->linkName()) == 1 &&
                          buildClone && symbols.count(buildClone->linkName()) == 1 &&
                          unusedClone && symbols.count(unusedClone->linkName()) == 1 &&
                          bumpClone && symbols.count(bumpClone->linkName()) == 1,
                      targetName + " reachable const interface specializations emitted once");
                check(symbols.count(neverLink) == 0 && symbols.count(arrFourLink) == 0,
                      targetName + " unused const interface specializations absent");
            }
        }
    }

    expectClean("const interface impl contract alpha renamed expression",
                "namespace Alpha; public struct Buf<const N: i32> { public [i32; N] D; } "
                "public interface I { i32 F<const N: i32>(Buf<N * 2 + 1> b); } "
                "public struct S { public i32 x; } "
                "impl I for S { i32 F<const M: i32>(Buf<M * 2 + 1> b) => M; } "
                "public i32 Main() => 0;");
    expectCode("const interface contract expression shape mismatch",
               "namespace Bad; public struct Buf<const N: i32> { public [i32; N] D; } "
               "public interface I { i32 F<const N: i32>(Buf<N + 1> b); } "
               "public struct S { public i32 x; } "
               "impl I for S { i32 F<const M: i32>(Buf<1 + M> b) => M; } "
               "public i32 Main() => 0;",
               "E0229");
    expectCode("non-invertible const expression non-generic override",
               "namespace Bad; public struct Buf<const N: i32> { public [i32; N] D; } "
               "public interface I { i32 F<const N: i32>(Buf<N * 2> b) => N; } "
               "public struct S { public i32 x; } impl I for S { i32 F(Buf<4> b) => 2; } "
               "public i32 Main() => 0;",
               "E0229");
    expectCode("stored const binding explicit call mismatch",
               "namespace Bad; public interface I { i32 F<const N: i32>(in [i32; N] a) => N; } "
               "public struct S { public i32 x; } "
               "impl I for S { i32 F(in [i32; 2] a) => 2; } "
               "public i32 Main() { S s = S(0); [i32; 2] a = [1, 2]; return s.F::<3>(a); }",
               "E0310");
    expectCode("stored const binding inferred call mismatch",
               "namespace Bad; public interface I { i32 F<const N: i32>(in [i32; N] a) => N; } "
               "public struct S { public i32 x; } "
               "impl I for S { i32 F(in [i32; 2] a) => 2; } "
               "public i32 Main() { S s = S(0); [i32; 3] a = [1, 2, 3]; return s.F(a); }",
               "E0310");
    expectCode("const generic interface explicit arity",
               "namespace Bad; public interface I { i32 F<const N: i32>(in [i32; N] a) => N; } "
               "public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(0); [i32; 2] a = [1, 2]; return s.F::<2, 3>(a); }",
               "E0502");
    expectCode("const generic interface type argument for const position",
               "namespace Bad; public interface I { i32 F<const N: i32>() => N; } "
               "public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(1); return s.F::<i32>(); }",
               "E0901");
    expectCode("const generic interface const argument for type position",
               "namespace Bad; public interface I { i32 Pick<U>(U x) => 0; } "
               "public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(1); return s.Pick::<3>(1); }",
               "E0901");
    expectCode("const generic interface boolean result argument",
               "namespace Bad; public struct Buf<const N: i32> { public [i32; N] D; } "
               "public interface I { i32 F<const N: i32>(Buf<(N > 0)> b) => 0; } "
               "public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(0); [i32; 1] a = [0]; Buf<1> b = Buf::<1>(a); "
               "return s.F::<2>(b); }",
               "E0901");
    expectCode("const generic interface missing inference",
               "namespace Bad; public interface I { i32 F<const N: i32>() => N; } "
               "public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(0); return s.F(); }",
               "E0902");
    expectCode("const generic interface non-invertible inference pattern",
               "namespace Bad; public struct Buf<const N: i32> { public [i32; N] D; } "
               "public interface I { i32 Half<const N: i32>(Buf<N * 2> b) => N; } "
               "public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(0); [i32; 4] a = [1, 2, 3, 4]; "
               "Buf<4> b = Buf::<4>(a); return s.Half(b); }",
               "E0902");
    expectCode("const generic interface conflicting inference",
               "namespace Bad; public interface I { i32 F<const N: i32>(in [i32; N] a, "
               "in [i32; N] b) => N; } public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(0); [i32; 2] a = [1, 2]; [i32; 3] b = [1, 2, 3]; "
               "return s.F(a, b); }",
               "E0903");
    expectCode("const generic interface growing recursion default",
               "namespace Bad; public interface I { i32 Loop<const N: i32>() => "
               "this.Loop::<N + 1>(); } public struct S { public i32 x; } impl I for S {} "
               "public i32 Main() { S s = S(0); return s.Loop::<1>(); }",
               "E0506");
    expectCode("const generic interface growing recursion impl override",
               "namespace Bad; public interface I { i32 Loop<const N: i32>(); } "
               "public struct S { public i32 x; } "
               "impl I for S { i32 Loop<const N: i32>() => this.Loop::<N + 1>(); } "
               "public i32 Main() { S s = S(0); return s.Loop::<1>(); }",
               "E0506");
    expectCode("const generic interface invalid parameter kind",
               "namespace Bad; public interface I { i32 F<const N: i64>() => 0; } "
               "public i32 Main() => 0;",
               "E0900");
}

void testInterfaceConstShadowingRegressions() {
    const std::string source = R"(
namespace ConstShadow;
public struct Buf<const N: i32> {
    public [i32; N] Data;
    public i32 Len() => N;
}
public delegate i32 Unary(i32 x);
public enum ShadowBox {
    Empty,
    Some(i32),
}
public interface I {
    i32 ImplParam<const N: i32>(in [i32; N] a, i32 N);
    i32 ImplBuf<const N: i32>(Buf<N> b, i32 N);
    i32 ParamShadow<const N: i32>(in [i32; N] a, i32 N) => N + a[0];
    i32 BufShadow<const N: i32>(Buf<N> b, i32 N) => N + b.Len();
    i32 LocalShadow<const N: i32>() {
        mut i32 inner = 0;
        {
            i32 N = 2;
            inner = N;
        }
        return inner * 10 + N;
    }
    i32 ForShadow<const N: i32>() {
        mut i32 total = 0;
        for (mut i32 N = 1; N <= 2; N += 1) { total += N; }
        return total * 10 + N;
    }
    i32 MatchShadow<const N: i32>(ShadowBox b) => match (b) {
        ShadowBox.Some(N) => N + 1,
        ShadowBox.Empty => N,
    };
    i32 ClosureShadow<const N: i32>(i32 seed) {
        Unary f = (i32 N) => N + 1;
        return f(seed) * 10 + N;
    }
}
public struct Host { public i32 x; }
impl I for Host {
    i32 ImplParam<const M: i32>(in [i32; M] a, i32 M) => M + a[0];
    i32 ImplBuf<const M: i32>(Buf<M> b, i32 M) => M + b.Len();
}
public i32 ValueShadow<const N: i32>(i32 N) => N;
public i32 ArrayShadow<const N: i32>(in [i32; N] a, i32 N) => N + a[0];
public i32 BufShadowFree<const N: i32>(Buf<N> b, i32 N) => N + b.Len();
public i32 Main() {
    Host h = Host(0);
    [i32; 2] two = [5, 6];
    [i32; 3] three = [7, 8, 9];
    Buf<3> b3 = Buf::<3>(three);
    i32 a = h.ImplParam(two, 30);
    i32 b = h.ImplBuf(b3, 40);
    i32 c = h.ParamShadow(two, 30);
    i32 d = h.BufShadow(b3, 40);
    i32 e = h.LocalShadow::<3>();
    i32 f = h.ForShadow::<3>();
    i32 g = h.MatchShadow::<5>(ShadowBox.Some(7));
    i32 i = h.ClosureShadow::<3>(5);
    i32 j = ValueShadow::<7>(3);
    i32 k = ArrayShadow(two, 30);
    i32 l = BufShadowFree(b3, 40);
    return a + b + c + d + e + f + g + i + j + k + l;
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "const parameter value-shadowing regressions analyze cleanly");
    if (diags.hasErrors()) {
        printErrors(diags);
    } else {
        const StructDef* host = nullptr;
        for (const auto& up : program.structs) {
            if (up && up->name == "Host" && up->templateOrigin < 0) host = up.get();
        }
        const StructDef* buf3 = concreteStruct(program, "Buf", {"3"});
        check(host && buf3, "shadowing host and Buf<3> present");
        if (host && buf3) {
            const Function* implParam = methodClone(program, host->id, "ImplParam", {"2"});
            const Function* implBuf = methodClone(program, host->id, "ImplBuf", {"3"});
            const Function* paramShadow = methodClone(program, host->id, "ParamShadow", {"2"});
            const Function* bufShadow = methodClone(program, host->id, "BufShadow", {"3"});
            const Function* localShadow = methodClone(program, host->id, "LocalShadow", {"3"});
            const Function* forShadow = methodClone(program, host->id, "ForShadow", {"3"});
            const Function* matchShadow = methodClone(program, host->id, "MatchShadow", {"5"});
            const Function* closureShadow = methodClone(program, host->id, "ClosureShadow", {"3"});
            check(implParam && implBuf && paramShadow && bufShadow && localShadow &&
                      forShadow && matchShadow && closureShadow,
                  "const value-shadowing interface specializations present");
            if (implParam) {
                check(implParam->params.size() == 3 && implParam->params[1].type.isArray() &&
                          implParam->params[1].type.arrayLength == 2 &&
                          !implParam->params[1].type.arrayLengthExpr &&
                          implParam->params[2].name == "M" &&
                          implParam->params[2].type == Type::I32,
                      "impl parameter shadow keeps concrete array signature");
                const Expr* ret = returnedExpr(implParam);
                check(ret && ret->kind == Expr::Kind::Binary &&
                          ret->op == TokenKind::Plus && ret->a &&
                          ret->a->kind == Expr::Kind::Var && ret->a->name == "M",
                      "impl parameter shadow body keeps value parameter M");
            }
            if (implBuf) {
                check(implBuf->params.size() == 3 &&
                          implBuf->params[1].type.structId == buf3->id &&
                          implBuf->params[2].name == "M",
                      "impl Buf parameter shadow keeps concrete Buf<3> signature");
                const Expr* ret = returnedExpr(implBuf);
                check(ret && ret->kind == Expr::Kind::Binary &&
                          ret->a && ret->a->kind == Expr::Kind::Var &&
                          ret->a->name == "M",
                      "impl Buf parameter shadow body keeps value parameter M");
            }
            if (paramShadow) {
                check(paramShadow->params.size() == 3 &&
                          paramShadow->params[1].type.arrayLength == 2 &&
                          paramShadow->params[2].name == "N",
                      "default parameter shadow keeps array signature with value N");
                const Expr* ret = returnedExpr(paramShadow);
                check(ret && ret->kind == Expr::Kind::Binary &&
                          ret->a && ret->a->kind == Expr::Kind::Var &&
                          ret->a->name == "N",
                      "default parameter shadow body keeps value parameter N");
            }
            if (bufShadow) {
                check(bufShadow->params.size() == 3 &&
                          bufShadow->params[1].type.structId == buf3->id &&
                          bufShadow->params[2].name == "N",
                      "default Buf parameter shadow keeps Buf<3> signature");
                const Expr* ret = returnedExpr(bufShadow);
                check(ret && ret->kind == Expr::Kind::Binary &&
                          ret->a && ret->a->kind == Expr::Kind::Var &&
                          ret->a->name == "N",
                      "default Buf parameter shadow body keeps value parameter N");
            }
            if (localShadow && localShadow->body) {
                const Stmt* localN = findDeclStmt(*localShadow->body, "N");
                const Expr* ret = returnedExpr(localShadow);
                check(localN && localN->declaredType == Type::I32 &&
                          ret && ret->kind == Expr::Kind::Binary &&
                          ret->op == TokenKind::Plus && ret->b &&
                          ret->b->kind == Expr::Kind::IntLit &&
                          ret->b->intValue == 3,
                      "inner local N shadow returns to outer const N literal");
            }
            if (forShadow && forShadow->body) {
                const Stmt* forStmt = nullptr;
                for (const auto& stmt : forShadow->body->stmts) {
                    if (stmt && stmt->kind == Stmt::Kind::For) forStmt = stmt.get();
                }
                const Expr* ret = returnedExpr(forShadow);
                check(forStmt && forStmt->forInit && forStmt->forInit->name == "N" &&
                          ret && ret->kind == Expr::Kind::Binary && ret->b &&
                          ret->b->kind == Expr::Kind::IntLit && ret->b->intValue == 3,
                      "for-init N shadow does not leak into outer const N");
            }
            if (matchShadow) {
                const Expr* ret = returnedExpr(matchShadow);
                check(ret && ret->kind == Expr::Kind::Match && ret->matchArms.size() == 2 &&
                          ret->matchArms[0].body &&
                          ret->matchArms[0].body->kind == Expr::Kind::Binary &&
                          ret->matchArms[0].body->a &&
                          ret->matchArms[0].body->a->kind == Expr::Kind::Var &&
                          ret->matchArms[0].body->a->name == "N" &&
                          ret->matchArms[1].body &&
                          ret->matchArms[1].body->kind == Expr::Kind::IntLit &&
                          ret->matchArms[1].body->intValue == 5,
                      "match binding N shadows while empty arm keeps const N literal");
            }
            if (closureShadow && closureShadow->body) {
                const Stmt* closureDecl = findDeclStmt(*closureShadow->body, "f");
                const Expr* ret = returnedExpr(closureShadow);
                check(closureDecl && closureDecl->expr &&
                          closureDecl->expr->kind == Expr::Kind::DelegateValue,
                      "ClosureShadow clone stores closure delegate value");
                const Function* closureFn = nullptr;
                for (const auto& up : program.functions) {
                    if (up && up->isClosure) {
                        closureFn = up.get();
                        break;
                    }
                }
                const Expr* closureRet = returnedExpr(closureFn);
                check(closureFn && closureFn->params.size() == 2 &&
                          closureFn->params[1].name == "N" &&
                          closureRet && closureRet->kind == Expr::Kind::Binary &&
                          closureRet->a && closureRet->a->kind == Expr::Kind::Var &&
                          closureRet->a->name == "N",
                      "closure parameter N shadows const N in closure body");
                check(ret && ret->kind == Expr::Kind::Binary && ret->b &&
                          ret->b->kind == Expr::Kind::IntLit && ret->b->intValue == 3,
                      "outer return after closure keeps const N literal");
            }
            const Function* valueShadow = nullptr;
            const Function* arrayShadow = nullptr;
            const Function* bufShadowFree = nullptr;
            for (const auto& up : program.functions) {
                if (!up || up->isMethod) continue;
                if (up->name == "ValueShadow" && argsMatch(up->typeArgs, {"7"})) {
                    valueShadow = up.get();
                }
                if (up->name == "ArrayShadow" && argsMatch(up->typeArgs, {"2"})) {
                    arrayShadow = up.get();
                }
                if (up->name == "BufShadowFree" && argsMatch(up->typeArgs, {"3"})) {
                    bufShadowFree = up.get();
                }
            }
            check(valueShadow && arrayShadow && bufShadowFree,
                  "generic function value-shadow specializations present");
            if (valueShadow) {
                const Expr* ret = returnedExpr(valueShadow);
                check(valueShadow->params.size() == 1 &&
                          valueShadow->params[0].name == "N" &&
                          valueShadow->params[0].type == Type::I32 &&
                          ret && ret->kind == Expr::Kind::Var && ret->name == "N",
                      "generic function parameter N shadows const N in body");
            }
            if (arrayShadow) {
                const Expr* ret = returnedExpr(arrayShadow);
                check(arrayShadow->params.size() == 2 &&
                          arrayShadow->params[0].type.isArray() &&
                          arrayShadow->params[0].type.arrayLength == 2 &&
                          !arrayShadow->params[0].type.arrayLengthExpr &&
                          ret && ret->kind == Expr::Kind::Binary && ret->a &&
                          ret->a->kind == Expr::Kind::Var && ret->a->name == "N",
                      "generic function array signature uses const N and body uses value N");
            }
            if (bufShadowFree) {
                const Expr* ret = returnedExpr(bufShadowFree);
                check(bufShadowFree->params.size() == 2 &&
                          bufShadowFree->params[0].type.structId == buf3->id &&
                          ret && ret->kind == Expr::Kind::Binary && ret->a &&
                          ret->a->kind == Expr::Kind::Var && ret->a->name == "N",
                      "generic function Buf signature uses const N and body uses value N");
            }
        }
    }
}

} // namespace

void testGenericDelegateMethodInference() {
    const std::string source = R"(
namespace GDM;
public delegate R Transform<T, R>(T value);
public delegate R Other<T, R>(T value);
public struct Box<T> {
    public T Value;
    public R Apply<U, R>(Transform<U, R> f, U value) => f(value);
    public R Run<U>(Transform<T, U> f) => f(Value);
    public i32 Weighted<const N: i32>(Transform<i32, i32> f, i32 value) => f(value) + N;
}
public enum Maybe<T> {
    None, Some(T),
    public Maybe<U> Map<U>(Transform<T, U> f) => match (this) {
        Maybe.None => Maybe::<U>.None,
        Maybe.Some(v) => Maybe::<U>.Some(f(v)),
    };
}
private i32 Inc(i32 x) => x + 1;
private str Render(i32 x) => x > 0 ? "pos" : "neg";
private R FreeApply<A, B>(Transform<A, B> f, A value) => f(value);
public i32 Main() {
    Box<i32> box = Box::<i32>(40);
    Transform<i32, i32> inc = Inc;
    Transform<i32, str> render = Render;
    i32 a = box.Run(inc);
    i32 b = box.Apply(inc, 41);
    i32 c = box.Weighted::<2>(inc, 40);
    i32 explicitRun = box.Run::<i32>(inc);
    Maybe<i32> maybe = Maybe::<i32>.Some(41);
    Maybe<str> mapped = maybe.Map(render);
    Maybe<str> mappedExplicit = maybe.Map::<str>(render);
    i32 d = FreeApply(inc, 41);
    return a + b + c + explicitRun + d;
}
)";
    Diagnostics diags;
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "generic delegate method inference source should analyze cleanly");
    if (diags.hasErrors()) {
        printErrors(diags);
        return;
    }
    const StructDef* box = concreteStruct(program, "Box", {"i32"});
    const EnumDef* maybeI = concreteEnum(program, "Maybe", {"i32"});
    const EnumDef* maybeS = concreteEnum(program, "Maybe", {"str"});
    const DelegateDef* transformII = nullptr;
    const DelegateDef* transformIS = nullptr;
    for (const auto& up : program.delegates) {
        if (!up || up->name != "Transform" || up->templateOrigin < 0) continue;
        if (up->typeArgs.size() == 2 && up->typeArgs[0] == Type::I32 &&
            up->typeArgs[1] == Type::I32) {
            transformII = up.get();
        } else if (up->typeArgs.size() == 2 && up->typeArgs[0] == Type::I32 &&
                   up->typeArgs[1] == Type::Str) {
            transformIS = up.get();
        }
    }
    check(box != nullptr && maybeI != nullptr && maybeS != nullptr &&
              transformII != nullptr && transformIS != nullptr,
          "generic delegate method clones and delegate instances present");
    if (!box || !maybeI || !maybeS || !transformII || !transformIS) return;
    const Function* runClone = methodClone(program, box->id, "Run", {"i32"});
    const Function* applyClone = methodClone(program, box->id, "Apply", {"i32", "i32"});
    const Function* weightedClone = methodClone(program, box->id, "Weighted", {"2"});
    const Function* mapClone = methodClone(program, maybeI->id, "Map", {"str"});
    check(runClone && applyClone && weightedClone && mapClone,
          "inferred generic delegate method clones present");
    if (runClone) {
        check(runClone->returnType == Type::I32 && runClone->params.size() == 2 &&
                  runClone->params[1].type.kind == Type::Kind::Delegate &&
                  runClone->params[1].type.delegateId == transformII->id &&
                  runClone->params[1].type.typeArgs.size() == 2 &&
                  runClone->params[1].type.typeArgs[0] == Type::I32 &&
                  runClone->params[1].type.typeArgs[1] == Type::I32,
              "Run inference from concrete generic delegate argument signature");
    }
    if (applyClone) {
        check(applyClone->returnType == Type::I32 && applyClone->params.size() == 3 &&
                  applyClone->params[1].type.kind == Type::Kind::Delegate &&
                  applyClone->params[1].type.delegateId == transformII->id &&
                  applyClone->params[2].type == Type::I32,
              "Apply inference binds both own parameters from concrete delegate");
    }
    if (weightedClone) {
        check(weightedClone->params.size() == 3 &&
                  weightedClone->params[1].type.kind == Type::Kind::Delegate &&
                  weightedClone->params[1].type.delegateId == transformII->id &&
                  weightedClone->params[2].type == Type::I32,
              "const generic method alongside concrete generic delegate parameter");
    }
    if (mapClone) {
        check(mapClone->returnType.kind == Type::Kind::PayloadEnum ||
                  mapClone->returnType.isEnum(),
              "generic enum method Map return type present");
        check(mapClone->returnType.enumId == maybeS->id &&
                  mapClone->params.size() == 3 &&
                  mapClone->params[1].type.kind == Type::Kind::Delegate &&
                  mapClone->params[1].type.delegateId == transformIS->id,
              "generic enum method inference from concrete generic delegate argument");
    }
    const Function* freeClone = nullptr;
    for (const auto& up : program.functions) {
        if (up && !up->isMethod && up->name == "FreeApply" && up->templateOrigin >= 0) {
            freeClone = up.get();
        }
    }
    check(freeClone != nullptr && freeClone->params.size() == 2 &&
              freeClone->params[0].type.kind == Type::Kind::Delegate &&
              freeClone->params[0].type.delegateId == transformII->id &&
              freeClone->params[1].type == Type::I32,
          "free generic function inference from concrete generic delegate argument");
    checkEq(countMethodClones(program, box->id, "Run", {"i32"}), 1,
            "inferred Run<i32> method clone cached once");
    checkEq(countMethodClones(program, box->id, "Apply", {"i32", "i32"}), 1,
            "inferred Apply<i32, i32> method clone cached once");
    checkEq(countMethodClones(program, box->id, "Weighted", {"2"}), 1,
            "const generic Weighted method clone cached once");

    const std::string mismatch = R"(
namespace GDM;
public delegate R Transform<T, R>(T value);
public delegate R Other<T, R>(T value);
public struct S {
    public i32 X;
    public R Apply<U, R>(Transform<U, R> f, U value) => f(value);
}
private i32 Inc(i32 x) => x + 1;
public i32 Main() {
    S s = S(1);
    Other<i32, i32> wrong = Inc;
    s.Apply(wrong, 41);
    return 0;
}
)";
    expectCode("generic method delegate inference template mismatch reports E0505", mismatch,
               "E0505");
}

int main() {
    testParserRetainsOwnParametersAndBounds();
    testValidationAndScopeDiagnostics();
    testCombinedSubstitutionBodiesAndClones();
    testInferenceAndArguments();
    testCacheIdentityRecursionAndGrowth();
    testBoundsAndProvenance();
    testManglingAndIdentityHelpers();
    testCodegenReachabilityAndAbi();
    testInterfaceGenericMethodEngine();
    testInterfaceConstGenericMethodEngine();
    testInterfaceConstShadowingRegressions();
    testGenericDelegateMethodInference();
    if (failures != 0) {
        std::cerr << failures << " generic method unit check(s) failed\n";
    }
    return failures == 0 ? 0 : 1;
}
