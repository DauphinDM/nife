#include "codegen/abi.h"
#include "codegen/codegen.h"
#include "codegen/x64.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "frontend/sema.h"
#include "machine/module.h"

#include <algorithm>
#include <initializer_list>
#include <iostream>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace nife;

namespace {

void analyzeSource(const std::string& source, Diagnostics& diags, Program& program) {
    Lexer lexer(source, diags);
    Parser parser(lexer.lex(), diags);
    program = parser.parse();
    if (!diags.hasErrors()) {
        Sema sema(program, diags, false);
        sema.analyze();
    }
}

void analyzeSources(std::initializer_list<std::string_view> sources, Diagnostics& diags,
                    Program& program) {
    program = Program{};
    for (const std::string_view source : sources) {
        const std::string text(source);
        Lexer lexer(text, diags);
        Parser parser(lexer.lex(), diags);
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
                if (method->ownerTemplateIndex >= 0) {
                    method->ownerTemplateIndex += structTemplateBase;
                }
            }
            program.structTemplates.push_back(std::move(def));
        }
        const int enumTemplateBase = static_cast<int>(program.enumTemplates.size());
        for (auto& def : part.enumTemplates) {
            for (auto& method : def->methods) {
                if (method->ownerTemplateIndex >= 0) {
                    method->ownerTemplateIndex += enumTemplateBase;
                }
            }
            program.enumTemplates.push_back(std::move(def));
        }
        for (auto& fn : part.functionTemplates) program.functionTemplates.push_back(std::move(fn));
        for (auto& def : part.delegateTemplates) {
            program.delegateTemplates.push_back(std::move(def));
        }
    }
    if (!diags.hasErrors()) {
        Sema sema(program, diags, false);
        sema.analyze();
    }
}

bool hasCode(const Diagnostics& diags, const std::string& code) {
    for (const auto& item : diags.items()) {
        if (item.code == code) return true;
    }
    return false;
}

void dump(const Diagnostics& diags) {
    for (const auto& item : diags.items()) {
        std::cerr << item.code << ": " << item.message << '\n';
    }
}

bool expectClean(const std::string& label, const std::string& source, Program* out = nullptr) {
    Diagnostics diags;
    Program program;
    analyzeSource(source, diags, program);
    if (diags.hasErrors()) {
        std::cerr << label << ": expected clean analysis\n";
        dump(diags);
        return false;
    }
    if (out) *out = std::move(program);
    return true;
}

bool expectCode(const std::string& label, const std::string& source,
                const std::string& code) {
    Diagnostics diags;
    Program program;
    analyzeSource(source, diags, program);
    if (!hasCode(diags, code)) {
        std::cerr << label << ": expected " << code << '\n';
        dump(diags);
        return false;
    }
    return true;
}

bool expectCleanSources(const std::string& label,
                        std::initializer_list<std::string_view> sources) {
    Diagnostics diags;
    Program program;
    analyzeSources(sources, diags, program);
    if (diags.hasErrors()) {
        std::cerr << label << ": expected clean analysis\n";
        dump(diags);
        return false;
    }
    return true;
}

bool expectCodeSources(const std::string& label,
                       std::initializer_list<std::string_view> sources,
                       const std::string& code) {
    Diagnostics diags;
    Program program;
    analyzeSources(sources, diags, program);
    if (!hasCode(diags, code)) {
        std::cerr << label << ": expected " << code << '\n';
        dump(diags);
        return false;
    }
    return true;
}

const DelegateDef* delegateTemplateNamed(const Program& program, std::string_view name) {
    for (const auto& up : program.delegateTemplates) {
        if (up && up->name == name) return up.get();
    }
    return nullptr;
}

const DelegateDef* delegateInstance(const Program& program, std::string_view name,
                                    std::initializer_list<std::string_view> args) {
    for (const auto& up : program.delegates) {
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

int countDelegateInstances(const Program& program, std::string_view name) {
    int count = 0;
    for (const auto& up : program.delegates) {
        if (up && up->name == name && up->templateOrigin >= 0) ++count;
    }
    return count;
}

const Function* freeFunctionNamed(const Program& program, std::string_view name) {
    for (const auto& up : program.functions) {
        if (up && !up->isMethod && up->name == name && up->templateOrigin < 0) {
            return up.get();
        }
    }
    return nullptr;
}

bool testGenericDelegateAstAndParser() {
    const std::string source = R"(
namespace Meta;
public delegate R Transform<T, R>(T value);
public delegate void Visit<T>(T item);
public delegate R Chain<T, R>(Transform<T, R> f, T value);
public delegate i32 Plain(i32 x);
private T After(i32 x) => x;
)";
    Diagnostics diags;
    Lexer lexer(source, diags);
    Parser parser(lexer.lex(), diags);
    Program program = parser.parse();
    if (diags.hasErrors()) {
        std::cerr << "generic delegate parser source failed\n";
        dump(diags);
        return false;
    }
    if (program.delegateTemplates.size() != 3 || program.delegates.size() != 1) {
        std::cerr << "generic delegate template/concrete routing mismatch\n";
        return false;
    }
    const DelegateDef* transform = delegateTemplateNamed(program, "Transform");
    const DelegateDef* visit = delegateTemplateNamed(program, "Visit");
    const DelegateDef* chain = delegateTemplateNamed(program, "Chain");
    if (!transform || !visit || !chain || program.delegates[0]->name != "Plain") {
        std::cerr << "generic delegate template metadata missing\n";
        return false;
    }
    if (!transform->isGeneric() || transform->typeParams.size() != 2 ||
        transform->typeParams[0].name != "T" || transform->typeParams[1].name != "R" ||
        transform->typeParams[0].isConst || transform->typeParams[1].isConst ||
        transform->returnType != Type::typeParam("R") || transform->params.size() != 1 ||
        transform->params[0].name != "value" ||
        transform->params[0].type != Type::typeParam("T") ||
        transform->params[0].mode != Mode::Value) {
        std::cerr << "generic delegate parser return/parameter fixup mismatch\n";
        return false;
    }
    if (!visit->isGeneric() || visit->typeParams.size() != 1 ||
        visit->typeParams[0].name != "T" || visit->returnType != Type::Void ||
        visit->params.size() != 1 ||
        visit->params[0].type != Type::typeParam("T")) {
        std::cerr << "void generic delegate template metadata mismatch\n";
        return false;
    }
    if (!chain->isGeneric() || chain->returnType != Type::typeParam("R") ||
        chain->params.size() != 2 || chain->params[0].name != "f" ||
        chain->params[0].type.kind != Type::Kind::Struct ||
        chain->params[0].type.name != "Transform" ||
        !chain->params[0].type.hasExplicitTypeArgs ||
        chain->params[0].type.typeArgs.size() != 2 ||
        chain->params[0].type.typeArgs[0] != Type::typeParam("T") ||
        chain->params[0].type.typeArgs[1] != Type::typeParam("R") ||
        chain->params[1].type != Type::typeParam("T")) {
        std::cerr << "nested generic delegate template parameter metadata mismatch\n";
        return false;
    }
    const DelegateDef& plain = *program.delegates[0];
    if (plain.isGeneric() || !plain.typeParams.empty() || plain.templateOrigin != -1 ||
        plain.returnType != Type::I32 || plain.params.size() != 1 ||
        plain.params[0].type != Type::I32) {
        std::cerr << "concrete delegate declaration metadata mismatch\n";
        return false;
    }
    const Function* after = freeFunctionNamed(program, "After");
    if (!after || after->returnType.kind != Type::Kind::Struct ||
        after->returnType.name != "T") {
        std::cerr << "delegate type-parameter scope leaked after declaration\n";
        return false;
    }
    Type display = Type::delegateType(7, "Transform");
    display.typeArgs = {Type::I32, Type::Str};
    display.hasExplicitTypeArgs = true;
    if (typeName(display) != "Transform<i32, str>") {
        std::cerr << "generic delegate typeName display mismatch: " << typeName(display) << '\n';
        return false;
    }
    return true;
}

bool testGenericDelegateLookupAndLayout() {
    const std::string source = R"(
namespace Lookup;
public delegate R Transform<T, R>(T value);
public delegate R Unused<T, R>(T value);
private i32 Inc(i32 x) => x + 1;
private str Render(i32 x) => x > 0 ? "pos" : "neg";
private i32 Never<T>(Transform<u32, i32> f) => 0;
private i32 UseA(Transform<i32, i32> f, Transform<i32, str> g) => f(1) + (g(2) == "pos" ? 1 : 0);
private i32 UseB(Transform<i32, i32> f) => f(2);
private i32 UseIn(in Transform<i32, i32> f) => f(3);
private Transform<i32, i32> Make() => Inc;
public struct Holder {
    public Transform<i32, i32> First;
    public Transform<i32, str> Second;
    public i32 N;
    public i32 Read() => First(41);
}
public i32 Main() {
    Transform<i32, i32> a = Inc;
    Transform<i32, str> b = Render;
    Transform<str, i32> c = (str s) => s == "x" ? 1 : 0;
    return a(1) + (b(2) == "pos" ? 1 : 0) + c("x");
}
)";
    Diagnostics diags;
    Program program;
    analyzeSource(source, diags, program);
    if (diags.hasErrors()) {
        std::cerr << "generic delegate lookup source failed\n";
        dump(diags);
        return false;
    }
    if (program.delegateTemplates.size() != 2 || program.delegates.size() != 3) {
        std::cerr << "unused generic delegate templates/instances produced clones\n";
        return false;
    }
    const DelegateDef* transform = delegateTemplateNamed(program, "Transform");
    const DelegateDef* unused = delegateTemplateNamed(program, "Unused");
    if (!transform || !unused) {
        std::cerr << "generic delegate templates missing after lookup\n";
        return false;
    }
    int templateIndex = -1;
    for (std::size_t i = 0; i < program.delegateTemplates.size(); ++i) {
        if (program.delegateTemplates[i].get() == transform) {
            templateIndex = static_cast<int>(i);
        }
    }
    const DelegateDef* cloneA = delegateInstance(program, "Transform", {"i32", "i32"});
    const DelegateDef* cloneB = delegateInstance(program, "Transform", {"i32", "str"});
    const DelegateDef* cloneC = delegateInstance(program, "Transform", {"str", "i32"});
    if (!cloneA || !cloneB || !cloneC || countDelegateInstances(program, "Transform") != 3 ||
        delegateInstance(program, "Unused", {"i32", "str"}) != nullptr) {
        std::cerr << "generic delegate instance cache mismatch\n";
        return false;
    }
    if (cloneA == cloneB || cloneB == cloneC || cloneA == cloneC || cloneA->id == cloneB->id ||
        cloneA->id == cloneC->id) {
        std::cerr << "distinct generic delegate instances share id/object\n";
        return false;
    }
    for (const DelegateDef* clone : {cloneA, cloneB, cloneC}) {
        if (clone->isGeneric() || !clone->typeParams.empty() ||
            clone->templateOrigin != templateIndex || clone->id < 0 ||
            static_cast<std::size_t>(clone->id) >= program.delegates.size() ||
            program.delegates[static_cast<std::size_t>(clone->id)].get() != clone ||
            clone->params.size() != 1 || clone->params[0].name != "value" ||
            clone->params[0].mode != Mode::Value) {
            std::cerr << "generic delegate clone metadata mismatch\n";
            return false;
        }
    }
    if (cloneA->returnType != Type::I32 || cloneA->params[0].type != Type::I32 ||
        cloneA->typeArgs.size() != 2 || cloneA->typeArgs[0] != Type::I32 ||
        cloneA->typeArgs[1] != Type::I32) {
        std::cerr << "Transform<i32, i32> clone signature mismatch\n";
        return false;
    }
    if (cloneB->returnType != Type::Str || cloneB->params[0].type != Type::I32 ||
        cloneB->typeArgs.size() != 2 || cloneB->typeArgs[0] != Type::I32 ||
        cloneB->typeArgs[1] != Type::Str) {
        std::cerr << "Transform<i32, str> clone signature mismatch\n";
        return false;
    }
    if (cloneC->returnType != Type::I32 || cloneC->params[0].type != Type::Str ||
        cloneC->typeArgs.size() != 2 || cloneC->typeArgs[0] != Type::Str ||
        cloneC->typeArgs[1] != Type::I32) {
        std::cerr << "Transform<str, i32> clone signature mismatch\n";
        return false;
    }
    const Function* useA = freeFunctionNamed(program, "UseA");
    const Function* useB = freeFunctionNamed(program, "UseB");
    const Function* useIn = freeFunctionNamed(program, "UseIn");
    const Function* make = freeFunctionNamed(program, "Make");
    if (!useA || !useB || !useIn || !make || useA->params.size() != 2 ||
        useB->params.size() != 1 || useIn->params.size() != 1) {
        std::cerr << "generic delegate signature helper functions missing\n";
        return false;
    }
    const Type& useAA = useA->params[0].type;
    const Type& useAB = useA->params[1].type;
    if (useAA.kind != Type::Kind::Delegate || useAA.delegateId != cloneA->id ||
        useAA.name != "Transform" || useAA.typeArgs.size() != 2 ||
        useAA.typeArgs[0] != Type::I32 || useAA.typeArgs[1] != Type::I32 ||
        useAA.hasExplicitTypeArgs || typeName(useAA) != "Transform<i32, i32>") {
        std::cerr << "resolved concrete delegate type metadata mismatch (A)\n";
        return false;
    }
    if (useAB.kind != Type::Kind::Delegate || useAB.delegateId != cloneB->id ||
        useAB.typeArgs.size() != 2 || useAB.typeArgs[0] != Type::I32 ||
        useAB.typeArgs[1] != Type::Str || useAB.hasExplicitTypeArgs ||
        typeName(useAB) != "Transform<i32, str>") {
        std::cerr << "resolved concrete delegate type metadata mismatch (B)\n";
        return false;
    }
    if (useB->params[0].type.delegateId != cloneA->id ||
        useIn->params[0].type.delegateId != cloneA->id ||
        useIn->params[0].mode != Mode::In ||
        make->returnType.delegateId != cloneA->id) {
        std::cerr << "same generic delegate instance not reused across uses\n";
        return false;
    }
    const StructDef* holder = nullptr;
    for (const auto& up : program.structs) {
        if (up && up->name == "Holder") holder = up.get();
    }
    if (!holder || holder->fields.size() != 3 || holder->size != 40 || holder->align != 8 ||
        !holder->ownedFields.empty() || holder->fields[0].offset != 0 ||
        holder->fields[1].offset != 16 || holder->fields[2].offset != 32 ||
        holder->fields[0].type.delegateId != cloneA->id ||
        holder->fields[1].type.delegateId != cloneB->id) {
        std::cerr << "struct with generic delegate fields layout mismatch\n";
        return false;
    }
    const Type holderType = Type::structType(holder->id, holder->name);
    if (!abi::classifySysV(holderType, program).inMemory() ||
        abi::classifyWindows(holderType, program).direct) {
        std::cerr << "generic delegate-containing struct ABI classification mismatch\n";
        return false;
    }
    for (const DelegateDef* clone : {cloneA, cloneB, cloneC}) {
        Type type = Type::delegateType(clone->id, clone->name);
        type.typeArgs = clone->typeArgs;
        type.hasExplicitTypeArgs = false;
        const abi::SysVClassification sysv = abi::classifySysV(type, program);
        const abi::WindowsClassification win = abi::classifyWindows(type, program);
        if (!type.isAggregate() || abi::detail::valueSize(type, program) != 16 ||
            !sysv.inMemory() || sysv.size != 16 || win.direct || !win.byReference ||
            !win.sret || win.size != 16) {
            std::cerr << "generic delegate 16-byte Copy ABI mismatch\n";
            return false;
        }
    }
    return true;
}

bool testGenericDelegateThunkSymbols() {
    const std::string source = R"(
namespace Thunk;
public delegate R Transform<T, R>(T value);
public delegate i32 Tagged<T>(i32 value);
private i32 Inc(i32 x) => x + 1;
private i32 Dead(i32 x) => x - 1;
private i32 UnusedFn() {
    Transform<i32, i32> f = Dead;
    return f(1);
}
public i32 Main() {
    Transform<i32, i32> a = Inc;
    Transform<i32, i32> b = Inc;
    Tagged<str> c = Inc;
    Transform<i32, i32> lit1 = (i32 x) => x + 1;
    Transform<i32, i32> lit2 = (i32 x) => x + 2;
    return a(1) + b(2) + c(3) + lit1(4) + lit2(5);
}
)";
    for (auto target : {Target::LinuxX64, Target::WindowsX64}) {
        Diagnostics diags;
        Program program;
        analyzeSource(source, diags, program);
        if (diags.hasErrors()) {
            std::cerr << "generic delegate thunk source failed\n";
            dump(diags);
            return false;
        }
        Diagnostics codegenDiags;
        Codegen codegen(program, codegenDiags, target, false);
        const MachineModule module = codegen.generate();
        if (codegenDiags.hasErrors()) {
            std::cerr << "generic delegate thunk codegen failed\n";
            dump(codegenDiags);
            return false;
        }
        std::set<std::string> names;
        int thunks = 0;
        int literals = 0;
        bool hasMain = false;
        for (const auto& symbol : module.symbols) {
            if (!names.insert(symbol.name).second) {
                std::cerr << "duplicate generic delegate codegen symbol " << symbol.name << '\n';
                return false;
            }
            if (symbol.name.find("$delegate$thunk$") != std::string::npos) ++thunks;
            if (symbol.name.find("$delegate$lit$") != std::string::npos) ++literals;
            if (symbol.name == "Thunk.Main") hasMain = true;
            if (symbol.name.find("Dead") != std::string::npos ||
                symbol.name.find("UnusedFn") != std::string::npos) {
                std::cerr << "unreachable generic delegate symbol emitted: " << symbol.name << '\n';
                return false;
            }
        }
        if (!hasMain || thunks != 2 || literals != 2) {
            std::cerr << "generic delegate thunk/literal symbol count mismatch: thunks=" << thunks
                      << " literals=" << literals << '\n';
            return false;
        }
    }
    const std::string sharedSource = R"(
namespace Shared;
public delegate R Transform<T, R>(T value);
export public i32 Api(i32 x) {
    Transform<i32, i32> f = (i32 y) => y + 1;
    return f(x);
}
public i32 Main() => 0;
)";
    for (auto target : {Target::LinuxX64, Target::WindowsX64}) {
        Diagnostics diags;
        Program program;
        analyzeSource(sharedSource, diags, program);
        if (diags.hasErrors()) {
            std::cerr << "shared generic delegate source failed\n";
            dump(diags);
            return false;
        }
        Diagnostics codegenDiags;
        Codegen codegen(program, codegenDiags, target, true);
        const MachineModule module = codegen.generate();
        if (codegenDiags.hasErrors() || module.exports.size() != 1 ||
            module.exports.front().name != "Api") {
            std::cerr << "shared generic delegate export surface mismatch\n";
            dump(codegenDiags);
            return false;
        }
        std::set<std::string> names;
        bool hasLiteral = false;
        for (const auto& symbol : module.symbols) {
            if (!names.insert(symbol.name).second) {
                std::cerr << "duplicate shared generic delegate symbol " << symbol.name << '\n';
                return false;
            }
            if (symbol.name.find("$delegate$lit$") != std::string::npos) hasLiteral = true;
        }
        if (!hasLiteral) {
            std::cerr << "shared generic delegate literal symbol missing\n";
            return false;
        }
    }
    return true;
}

bool testGenericDelegateMultiFileImports() {
    const std::string lib = "namespace Lib; public delegate R Transform<T, R>(T value);";
    if (!expectCleanSources("generic delegate whole namespace import",
                            {lib, "namespace App; using Lib; "
                                  "private i32 Apply(Transform<i32, i32> f, i32 x) => f(x); "
                                  "public i32 Main() => 0;"}) ||
        !expectCleanSources("generic delegate qualified cross-namespace use",
                            {lib, "namespace App; "
                                  "private i32 Apply(Lib.Transform<i32, i32> f, i32 x) => f(x); "
                                  "public i32 Main() => 0;"}) ||
        !expectCleanSources("generic delegate namespace alias import",
                            {lib, "namespace App; using Lib as L; "
                                  "private i32 Apply(L.Transform<i32, i32> f, i32 x) => f(x); "
                                  "public i32 Main() => 0;"}) ||
        !expectCleanSources("generic delegate selective import",
                            {lib, "namespace App; using Lib.Transform; "
                                  "private i32 Apply(Transform<i32, i32> f, i32 x) => f(x); "
                                  "public i32 Main() => 0;"}) ||
        !expectCleanSources("private generic delegate template same namespace across files",
                            {"namespace Priv; private delegate R Transform<T, R>(T value);",
                             "namespace Priv; private i32 Apply(Transform<i32, i32> f) => 0; "
                             "public i32 Main() => 0;"}) ||
        !expectCodeSources("private generic delegate template cross-namespace reports E0404",
                           {"namespace Priv; private delegate R Transform<T, R>(T value);",
                            "namespace App; using Priv; "
                            "private i32 Apply(Transform<i32, i32> f) => 0; "
                            "public i32 Main() => 0;"},
                           "E0404") ||
        !expectCodeSources("ambiguous imported generic delegate templates report E0332",
                           {"namespace Alpha; public delegate R Transform<T, R>(T value);",
                            "namespace Beta; public delegate R Transform<T, R>(T value);",
                            "namespace App; using Alpha; using Beta; "
                            "private i32 Apply(Transform<i32, i32> f) => 0; "
                            "public i32 Main() => 0;"},
                           "E0332") ||
        !expectCodeSources("ambiguous generic delegate and struct templates report E0332",
                           {"namespace Alpha; public delegate R Transform<T, R>(T value);",
                            "namespace Beta; public struct Transform<T> { public T Value; }",
                            "namespace App; using Alpha; using Beta; "
                            "private i32 Apply(Transform<i32, i32> f) => 0; "
                            "public i32 Main() => 0;"},
                           "E0332") ||
        !expectCleanSources("qualified ambiguous generic delegate templates",
                            {"namespace Alpha; public delegate R Transform<T, R>(T value);",
                             "namespace Beta; public delegate R Transform<T, R>(T value);",
                             "namespace App; using Alpha; using Beta; "
                             "private i32 Apply(Alpha.Transform<i32, i32> f) => 0; "
                             "public i32 Main() => 0;"})) {
        return false;
    }
    return true;
}

bool testGenericDelegateRecursion() {
    const std::string sameTuple = R"(
namespace Rec;
public delegate i32 Loop<T>(Loop<T> next, i32 value);
private i32 Use(Loop<i32> l) => 0;
public i32 Main() => 0;
)";
    {
        Diagnostics diags;
        Program program;
        analyzeSource(sameTuple, diags, program);
        if (diags.hasErrors()) {
            std::cerr << "same-tuple recursive generic delegate failed\n";
            dump(diags);
            return false;
        }
        const DelegateDef* clone = delegateInstance(program, "Loop", {"i32"});
        if (!clone || countDelegateInstances(program, "Loop") != 1 ||
            clone->params.size() != 2 ||
            clone->params[0].type.kind != Type::Kind::Delegate ||
            clone->params[0].type.delegateId != clone->id ||
            clone->params[0].type.typeArgs.size() != 1 ||
            clone->params[0].type.typeArgs[0] != Type::I32 ||
            typeName(clone->params[0].type) != "Loop<i32>") {
            std::cerr << "same-tuple recursive generic delegate clone mismatch\n";
            return false;
        }
    }
    const std::string mutual = R"(
namespace RecMutual;
public delegate i32 First<T>(Second<T> b);
public delegate i32 Second<T>(First<T> a);
private i32 Use(First<i32> f) => 0;
public i32 Main() => 0;
)";
    {
        Diagnostics diags;
        Program program;
        analyzeSource(mutual, diags, program);
        if (diags.hasErrors()) {
            std::cerr << "mutual same-tuple recursive generic delegate failed\n";
            dump(diags);
            return false;
        }
        const DelegateDef* first = delegateInstance(program, "First", {"i32"});
        const DelegateDef* second = delegateInstance(program, "Second", {"i32"});
        if (!first || !second || countDelegateInstances(program, "First") != 1 ||
            countDelegateInstances(program, "Second") != 1 ||
            first->params[0].type.delegateId != second->id ||
            second->params[0].type.delegateId != first->id) {
            std::cerr << "mutual same-tuple recursive generic delegate clone mismatch\n";
            return false;
        }
    }
    const std::string growing = R"(
namespace RecBad;
public struct Box<T> { public T Value; }
public delegate i32 Nest<T>(Nest<Box<T>> next);
private i32 Use(Nest<i32> n) => 0;
public i32 Main() => 0;
)";
    if (!expectCode("growing recursive generic delegate reports E0506", growing, "E0506")) {
        return false;
    }
    return true;
}

bool testGenericDelegateDiagnostics() {
    if (!expectClean("generic delegate template declaration",
                     "public delegate i32 D<T>(i32 x); public i32 Main() => 0;") ||
        !expectCode("generic delegate missing type arguments",
                    "namespace Bad; public delegate R Transform<T, R>(T value); "
                    "private i32 Use(Transform f) => 0; public i32 Main() => 0;",
                    "E0502") ||
        !expectCode("generic delegate too few type arguments",
                    "namespace Bad; public delegate R Transform<T, R>(T value); "
                    "private i32 Use(Transform<i32> f) => 0; public i32 Main() => 0;",
                    "E0502") ||
        !expectCode("generic delegate too many type arguments",
                    "namespace Bad; public delegate R Transform<T, R>(T value); "
                    "private i32 Use(Transform<i32, str, bool> f) => 0; "
                    "public i32 Main() => 0;",
                    "E0502") ||
        !expectCode("type arguments on non-generic delegate",
                    "namespace Bad; public delegate i32 Op(i32 x); "
                    "private i32 Use(Op<i32> f) => 0; public i32 Main() => 0;",
                    "E0502") ||
        !expectCode("generic delegate const type parameter",
                    "namespace Bad; "
                    "public delegate R Transform<T, const N: i32>(T value); "
                    "public i32 Main() => 0;",
                    "E0700") ||
        !expectCode("generic delegate bounded type parameter",
                    "namespace Bad; public interface Named { i32 Score(); } "
                    "public delegate T Transform<T: Named>(T value); "
                    "public i32 Main() => 0;",
                    "E0700") ||
        !expectCode("generic delegate duplicate type parameter",
                    "namespace Bad; public delegate i32 Pick<T, T>(i32 value); "
                    "public i32 Main() => 0;",
                    "E0501") ||
        !expectCode("generic delegate builtin type parameter",
                    "namespace Bad; public delegate i32 Pick<i32>(i32 value); "
                    "public i32 Main() => 0;",
                    "E0501") ||
        !expectCode("generic delegate shadowing type parameter",
                    "namespace Bad; public delegate i32 Pick<Pick>(i32 value); "
                    "public i32 Main() => 0;",
                    "E0501") ||
        !expectCode("duplicate generic delegate template",
                    "namespace Bad; public delegate R Transform<T, R>(T value); "
                    "public delegate R Transform<T, R>(T value); public i32 Main() => 0;",
                    "E0700") ||
        !expectCode("generic delegate template conflicts with concrete delegate",
                    "namespace Bad; public delegate i32 Transform(i32 value); "
                    "public delegate R Transform<T, R>(T value); public i32 Main() => 0;",
                    "E0700") ||
        !expectCode("generic delegate template conflicts with struct",
                    "namespace Bad; public struct Box { public i32 Value; } "
                    "public delegate R Box<T, R>(T value); public i32 Main() => 0;",
                    "E0700") ||
        !expectCode("generic delegate template conflicts with function",
                    "namespace Bad; public i32 Pick(i32 value) => value; "
                    "public delegate R Pick<T, R>(T value); public i32 Main() => 0;",
                    "E0700") ||
        !expectCode("generic delegate template conflicts with interface",
                    "namespace Bad; public interface Pick { i32 Value(); } "
                    "public delegate R Pick<T, R>(T value); public i32 Main() => 0;",
                    "E0700") ||
        !expectCode("generic delegate template conflicts with generic struct template",
                    "namespace Bad; public struct Box<U> { public U Value; } "
                    "public delegate R Box<T, R>(T value); public i32 Main() => 0;",
                    "E0700") ||
        !expectCode("generic delegate template conflicts with constant",
                    "namespace Bad; public const i32 Limit = 1; "
                    "public delegate R Limit<T, R>(T value); public i32 Main() => 0;",
                    "E0700") ||
        !expectCode("generic delegate template parameter mode",
                    "namespace Bad; public delegate R Transform<T, R>(ref T value); "
                    "public i32 Main() => 0;",
                    "E0700") ||
        !expectCode("generic delegate template duplicate parameter names",
                    "namespace Bad; public delegate R Transform<T, R>(T value, T value); "
                    "public i32 Main() => 0;",
                    "E0700") ||
        !expectCode("generic delegate unknown type argument",
                    "namespace Bad; public delegate R Transform<T, R>(T value); "
                    "private i32 Use(Transform<Missing, i32> f) => 0; public i32 Main() => 0;",
                    "E0205") ||
        !expectCode("generic delegate void type argument",
                    "namespace Bad; public delegate R Transform<T, R>(T value); "
                    "private i32 Use(Transform<void, i32> f) => 0; public i32 Main() => 0;",
                    "E0503") ||
        !expectCode("generic delegate buffer type argument",
                    "namespace Bad; public delegate R Transform<T, R>(T value); "
                    "private i32 Use(Transform<buffer, i32> f) => 0; public i32 Main() => 0;",
                    "E0503") ||
        !expectCode("generic delegate Move type argument",
                    "namespace Bad; public delegate R Transform<T, R>(T value); "
                    "public struct Owned { public buffer Data; } "
                    "private i32 Use(Transform<Owned, i32> f) => 0; public i32 Main() => 0;",
                    "E0503") ||
        !expectCode("generic delegate const expression argument",
                    "namespace Bad; public delegate R Transform<T, R>(T value); "
                    "private i32 Use(Transform<(1 + 2), i32> f) => 0; public i32 Main() => 0;",
                    "E0901") ||
        !expectCode("generic delegate delegate type argument",
                    "namespace Bad; public delegate R Transform<T, R>(T value); "
                    "public delegate T Holder<T>(T value); "
                    "private i32 Use(Holder<Transform<i32, str>> h) => 0; "
                    "public i32 Main() => 0;",
                    "E0704") ||
        !expectCode("generic delegate substituted array signature",
                    "namespace Bad; public delegate R Transform<T, R>(T value); "
                    "private i32 Use(Transform<[i32; 2], i32> f) => 0; public i32 Main() => 0;",
                    "E0700") ||
        !expectCode("generic delegate function reference mismatch",
                    "namespace Bad; public delegate R Transform<T, R>(T value); "
                    "private i32 Inc(i32 x) => x + 1; "
                    "public i32 Main() { Transform<i32, i64> f = Inc; return 0; }",
                    "E0701") ||
        !expectCode("generic delegate generic function target",
                    "namespace Bad; public delegate R Transform<T, R>(T value); "
                    "private T Id<T>(T x) => x; "
                    "public i32 Main() { Transform<i32, i32> f = Id; return 0; }",
                    "E0701") ||
        !expectCode("generic delegate literal without expected type",
                    "namespace Bad; public delegate R Transform<T, R>(T value); "
                    "public i32 Main() { i32 x = (i32 y) => y; return x; }",
                    "E0702") ||
        !expectCode("concrete generic delegate array element restriction",
                    "namespace Bad; public delegate R Transform<T, R>(T value); "
                    "private i32 Use([Transform<i32, i32>; 2] f) => 0; public i32 Main() => 0;",
                    "E0704") ||
        !expectCode("concrete generic delegate enum payload restriction",
                    "namespace Bad; public delegate R Transform<T, R>(T value); "
                    "public enum Holder { Empty, Full(Transform<i32, i32>) } "
                    "public i32 Main() => 0;",
                    "E0704") ||
        !expectCode("concrete generic delegate view restriction",
                    "namespace Bad; public delegate R Transform<T, R>(T value); "
                    "private i32 Use(Transform<i32, i32> f) { "
                    "ref Transform<i32, i32> v = f; return 0; } public i32 Main() => 0;",
                    "E0704") ||
        !expectCode("concrete generic delegate constant restriction",
                    "namespace Bad; public delegate R Transform<T, R>(T value); "
                    "const Transform<i32, i32> f = (i32 x) => x; public i32 Main() => 0;",
                    "E0704") ||
        !expectCode("concrete generic delegate ref parameter restriction",
                    "namespace Bad; public delegate R Transform<T, R>(T value); "
                    "private i32 Use(ref Transform<i32, i32> f) => 0; public i32 Main() => 0;",
                    "E0704") ||
        !expectCode("concrete generic delegate export restriction",
                    "namespace Bad; public delegate R Transform<T, R>(T value); "
                    "export public i32 Use(Transform<i32, i32> f) => 0; public i32 Main() => 0;",
                    "E0704") ||
        !expectCode("concrete generic delegate extern restriction",
                    "namespace Bad; public delegate R Transform<T, R>(T value); "
                    "extern(\"libc.so.6\", \"ucrtbase.dll\") void Use(Transform<i32, i32> f); "
                    "public i32 Main() => 0;",
                    "E0704") ||
        !expectCode("generic delegate capture escape",
                    "namespace Bad; public delegate R Transform<T, R>(T value); "
                    "private Transform<i32, i32> Make(i32 n) => (i32 x) => x + n; "
                    "public i32 Main() => 0;",
                    "E0711") ||
        !expectCode("generic delegate captures disallowed delegate value",
                    "namespace Bad; public delegate R Transform<T, R>(T value); "
                    "private i32 Inc(i32 x) => x + 1; "
                    "public i32 Main() { Transform<i32, i32> g = Inc; "
                    "Transform<i32, i32> f = (i32 x) => g(x); return f(1); }",
                    "E0710") ||
        !expectCode("generic delegate captures mutated scalar",
                    "namespace Bad; public delegate R Transform<T, R>(T value); "
                    "public i32 Main() { mut i32 n = 1; "
                    "Transform<i32, i32> f = (i32 x) => { n = x; return n; }; "
                    "return f(1); }",
                    "E0712")) {
        return false;
    }
    return true;
}

}

int main() {
    {
        const std::string source = R"(
public delegate i32 Transform(i32 value);
public delegate void Sink(i32 value);
public delegate i32 Make(i32 value);
public struct Holder { public Transform Fn; public i32 N; }
public i32 Main() => 0;
)";
        Diagnostics diags;
        Program program;
        analyzeSource(source, diags, program);
        if (diags.hasErrors() || program.delegates.size() != 3) {
            std::cerr << "delegate declaration analysis failed\n";
            dump(diags);
            return 1;
        }
        const DelegateDef& def = *program.delegates[0];
        if (def.name != "Transform" || !def.isPublic || def.returnType != Type::I32 ||
            def.params.size() != 1 || def.params[0].type != Type::I32 ||
            def.params[0].mode != Mode::Value) {
            std::cerr << "delegate metadata mismatch\n";
            return 1;
        }
        const Type type = Type::delegateType(def.id, def.name);
        const abi::SysVClassification sysv = abi::classifySysV(type, program);
        const abi::WindowsClassification win = abi::classifyWindows(type, program);
        if (!type.isAggregate() || abi::detail::valueSize(type, program) != 16 ||
            !sysv.inMemory() || sysv.size != 16 || win.direct ||
            !win.byReference || !win.sret || win.size != 16) {
            std::cerr << "delegate layout/ABI mismatch\n";
            return 1;
        }
        const StructDef* holder = nullptr;
        for (const auto& up : program.structs) {
            if (up->name == "Holder") holder = up.get();
        }
        if (!holder || holder->size != 24 || holder->align != 8 ||
            !holder->ownedFields.empty() || holder->fields[0].offset != 0 ||
            holder->fields[1].offset != 16) {
            std::cerr << "struct containing delegate layout mismatch\n";
            return 1;
        }
        const Type holderType = Type::structType(holder->id, holder->name);
        if (!abi::classifySysV(holderType, program).inMemory() ||
            abi::classifyWindows(holderType, program).direct) {
            std::cerr << "delegate-containing struct must be memory-class internally\n";
            return 1;
        }
        if (program.delegates.size() == 3 &&
            (program.delegates[1]->returnType != Type::Void ||
             program.delegates[2]->returnType != Type::I32)) {
            std::cerr << "delegate return types mismatch\n";
            return 1;
        }
    }

    for (auto target : {Target::LinuxX64, Target::WindowsX64}) {
        const std::string source = R"(
public delegate i32 Transform(i32 value);
private i32 Double(i32 x) => x * 2;
private i32 Triple(i32 x) => x * 3;
private i32 Unused() {
    Transform f = Triple;
    return f(1);
}
public i32 Main() {
    Transform f = Double;
    Transform g = (i32 x) => x + 1;
    return f(g(20));
}
)";
        Diagnostics diags;
        Program program;
        analyzeSource(source, diags, program);
        if (diags.hasErrors()) {
            std::cerr << "delegate codegen source failed\n";
            dump(diags);
            return 1;
        }
        const MachineModule module = Codegen(program, diags, target, false).generate();
        if (diags.hasErrors()) {
            std::cerr << "delegate codegen failed\n";
            dump(diags);
            return 1;
        }
        std::set<std::string> names;
        int delegateSymbols = 0;
        bool hasDouble = false;
        for (const auto& symbol : module.symbols) {
            if (!names.insert(symbol.name).second) {
                std::cerr << "duplicate codegen symbol " << symbol.name << '\n';
                return 1;
            }
            if (symbol.name.find("Unused") != std::string::npos ||
                symbol.name.find("Triple") != std::string::npos) {
                std::cerr << "unused function or thunk emitted\n";
                return 1;
            }
            if (symbol.name.find("$delegate$") != std::string::npos) ++delegateSymbols;
            if (symbol.name.find("Double") != std::string::npos) hasDouble = true;
        }
        if (!hasDouble || delegateSymbols != 2) {
            std::cerr << "reachable delegate thunk/literal or target missing\n";
            return 1;
        }
    }

    for (auto target : {Target::LinuxX64, Target::WindowsX64}) {
        const std::string source = R"(
public delegate i32 Transform(i32 value);
export public i32 Api(i32 x) {
    Transform f = (i32 y) => y + 1;
    return f(x);
}
public i32 Main() => 0;
)";
        Diagnostics diags;
        Program program;
        analyzeSource(source, diags, program);
        if (diags.hasErrors()) {
            std::cerr << "shared delegate source failed\n";
            dump(diags);
            return 1;
        }
        const MachineModule module = Codegen(program, diags, target, true).generate();
        if (diags.hasErrors() || module.exports.size() != 1 ||
            module.exports.front().name != "Api") {
            std::cerr << "shared delegate export surface mismatch\n";
            return 1;
        }
    }

    {
        x64::Assembler a;
        a.callReg(x64::Reg::RAX);
        a.callReg(x64::Reg::R8);
        a.callReg(x64::Reg::RBX);
        const std::vector<std::uint8_t> expected = {0xFF, 0xD0, 0x41, 0xFF, 0xD0, 0xFF, 0xD3};
        if (a.code != expected) {
            std::cerr << "callReg encoding mismatch\n";
            return 1;
        }
    }

    if (!expectClean("delegate generic parameter and return",
                     R"(
public delegate i32 Op(i32 x);
public struct Box<T> { public T Value; public Op Callback; }
private Op Make<T>() => (i32 x) => x + 1;
private T Use<T>(Op op, T v) => op(v as i32) as T;
public i32 Main() => Use::<i32>(Make::<i32>(), 1);
)") ||
        !expectClean("delegate remains a contextual identifier",
                     R"(
public delegate i32 Callback(i32 x);
public i32 Main() {
    i32 delegate = 3;
    return delegate == 3 ? 0 : 1;
}
)")) {
        return 1;
    }

    if (!expectCode("delegate mode param",
                    "public delegate i32 D(ref i32 x); public i32 Main() => 0;", "E0700") ||
        !expectCode("delegate mut param",
                    "public delegate i32 D(mut i32 x); public i32 Main() => 0;", "E0700") ||
        !expectCode("delegate void param",
                    "public delegate i32 D(void x); public i32 Main() => 0;", "E0700") ||
        !expectCode("delegate buffer param",
                    "public delegate i32 D(buffer x); public i32 Main() => 0;", "E0700") ||
        !expectCode("delegate buffer return",
                    "public delegate buffer D(i32 x); public i32 Main() => 0;", "E0700") ||
        !expectClean("unused generic delegate declaration",
                     "public delegate i32 D<T>(i32 x); public i32 Main() => 0;") ||
        !expectCode("delegate export modifier",
                    "export delegate i32 D(i32 x); public i32 Main() => 0;", "E0700") ||
        !expectCode("delegate duplicate",
                    "public delegate i32 D(i32 x); private delegate i32 D(i32 x); public i32 Main() => 0;",
                    "E0700") ||
        !expectCode("delegate conflict struct",
                    "public struct S { public i32 X; } public delegate i32 S(i32 x); public i32 Main() => 0;",
                    "E0700") ||
        !expectCode("delegate reference mismatch",
                    "public delegate i32 D(i64 x); private i32 F(i32 x) => x; public i32 Main() { D d = F; return 0; }",
                    "E0701") ||
        !expectCode("delegate reference generic",
                    "public delegate i32 D(i32 x); private T Id<T>(T x) => x; public i32 Main() { D d = Id; return 0; }",
                    "E0701") ||
        !expectCode("delegate reference unknown",
                    "public delegate i32 D(i32 x); public i32 Main() { D d = Missing; return 0; }",
                    "E0701") ||
        !expectCode("delegate reference external",
                    "public delegate i32 D(i32 x); extern(\"libc.so.6\", \"ucrtbase.dll\") i32 abs(i32 x); public i32 Main() { D d = abs; return 0; }",
                    "E0701") ||
        !expectCode("literal no expected",
                    "public i32 Main() { i32 x = (i32 y) => y; return x; }", "E0702") ||
        !expectCode("non-callable local",
                    "public i32 Main() { i32 x = 1; return x(); }", "E0703") ||
        !expectCode("non-callable field",
                    "public struct S { public i32 X; } public i32 Main() { S s = S(1); return s.X(); }",
                    "E0703") ||
        !expectCode("delegate constant",
                    "public delegate i32 D(i32 x); const D d = (i32 x) => x; public i32 Main() => 0;",
                    "E0704") ||
        !expectCode("delegate payload enum",
                    "public delegate i32 D(i32 x); public enum E { A(D) } public i32 Main() => 0;",
                    "E0704") ||
        !expectCode("delegate export boundary",
                    "public delegate i32 D(i32 x); export public i32 F(D d) => 0; public i32 Main() => 0;",
                    "E0704") ||
        !expectCode("delegate native boundary",
                    "public delegate i32 D(i32 x); extern(\"libc.so.6\", \"ucrtbase.dll\") void F(D d); public i32 Main() => 0;",
                    "E0704") ||
        !expectCode("delegate array",
                    "public delegate i32 D(i32 x); public i32 Main() { [D; 2] a = [D, D]; return 0; }",
                    "E0704") ||
        !expectCode("delegate ref parameter",
                    "public delegate i32 D(i32 x); private i32 F(ref D d) => d(1); public i32 Main() => 0;",
                    "E0704") ||
        !expectCode("delegate view",
                    "public delegate i32 D(i32 x); private i32 F(D d) { ref D v = d; return 0; } public i32 Main() => 0;",
                    "E0704") ||
        !expectClean("delegate ternary values",
                     "public delegate i32 D(i32 x); private i32 A(i32 x) => x + 1; private i32 B(i32 x) => x - 1; public i32 Main() { D a = A; D b = B; bool p = true; D c = p ? a : b; D d = false ? A : B; D e = p ? (p ? a : b) : A; return 0; }") ||
        !expectCode("capturing delegate ternary escape",
                    "public delegate i32 D(i32 x); private D Make(bool p, i32 n) => p ? (i32 x) => x + n : (i32 x) => x; public i32 Main() => 0;",
                    "E0711") ||
        !expectClean("capture local snapshot",
                     "public delegate i32 D(i32 x); public i32 Main() { i32 n = 1; D d = (i32 x) => x + n; return 0; }") ||
        !expectClean("capture parameter snapshot",
                     "public delegate i32 D(i32 x); private i32 F(i32 n) { D d = (i32 x) => x + n; return 0; } public i32 Main() => 0;") ||
        !expectCode("capture this",
                    "public delegate i32 D(i32 x); public struct S { public i32 N; public D Make() => (i32 x) => this.N + x; } public i32 Main() => 0;",
                    "E0710") ||
        !expectCode("capture implicit field",
                    "public delegate i32 D(i32 x); public struct S { public i32 N; public D Make() => (i32 x) => N + x; } public i32 Main() => 0;",
                    "E0710") ||
        !expectCode("capture implicit delegate field call",
                    "public delegate i32 D(i32 x); public struct S { public D Handler; public D Make() => (i32 x) => Handler(x); } public i32 Main() => 0;",
                    "E0710")) {
        return 1;
    }

    if (!testGenericDelegateAstAndParser() || !testGenericDelegateLookupAndLayout() ||
        !testGenericDelegateThunkSymbols() || !testGenericDelegateMultiFileImports() ||
        !testGenericDelegateRecursion() || !testGenericDelegateDiagnostics()) {
        return 1;
    }

    return 0;
}
