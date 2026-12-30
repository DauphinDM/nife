#include "codegen/codegen.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "frontend/sema.h"
#include "machine/module.h"

#include <algorithm>
#include <iostream>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace nife;

namespace {

void analyzeSource(const std::string& source, Diagnostics& diags, Program& program,
                   bool shared = false) {
    Lexer lexer(source, diags);
    Parser parser(lexer.lex(), diags);
    program = parser.parse();
    if (!diags.hasErrors()) {
        Sema sema(program, diags, shared);
        sema.analyze();
    }
}

void analyzeProgram(std::vector<Program>&& files, Diagnostics& diags, Program& program,
                    bool shared = false) {
    Program combined;
    for (auto& file : files) {
        for (auto& up : file.structs) combined.structs.push_back(std::move(up));
        for (auto& up : file.enums) combined.enums.push_back(std::move(up));
        for (auto& up : file.functions) combined.functions.push_back(std::move(up));
        for (auto& up : file.constants) combined.constants.push_back(std::move(up));
        for (auto& up : file.delegates) combined.delegates.push_back(std::move(up));
        for (auto& up : file.operators) combined.operators.push_back(std::move(up));
        for (auto& up : file.interfaces) combined.interfaces.push_back(std::move(up));
        for (auto& up : file.impls) combined.impls.push_back(std::move(up));
    }
    program = std::move(combined);
    Sema sema(program, diags, shared);
    sema.analyze();
}

Program parseFileSource(const std::string& source, Diagnostics& diags) {
    Lexer lexer(source, diags);
    Parser parser(lexer.lex(), diags);
    return parser.parse();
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

bool expectMultiClean(const std::string& label, const std::vector<std::string>& sources,
                      Program* out = nullptr) {
    Diagnostics diags;
    std::vector<Program> files;
    for (const auto& source : sources) files.push_back(parseFileSource(source, diags));
    if (diags.hasErrors()) {
        std::cerr << label << ": expected clean parsing\n";
        dump(diags);
        return false;
    }
    Program program;
    analyzeProgram(std::move(files), diags, program);
    if (diags.hasErrors()) {
        std::cerr << label << ": expected clean multi-file analysis\n";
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

bool expectMultiCode(const std::string& label, const std::vector<std::string>& sources,
                     const std::string& code) {
    Diagnostics diags;
    std::vector<Program> files;
    for (const auto& source : sources) files.push_back(parseFileSource(source, diags));
    if (diags.hasErrors()) {
        std::cerr << label << ": unexpected parse error\n";
        dump(diags);
        return false;
    }
    Program program;
    analyzeProgram(std::move(files), diags, program);
    if (!hasCode(diags, code)) {
        std::cerr << label << ": expected " << code << '\n';
        dump(diags);
        return false;
    }
    return true;
}

bool expectCodeMessage(const std::string& label, const std::string& source,
                       const std::string& code, const std::string& message) {
    Diagnostics diags;
    Program program;
    analyzeSource(source, diags, program);
    for (const auto& item : diags.items()) {
        if (item.code == code && item.message == message) return true;
    }
    std::cerr << label << ": expected " << code << ": " << message << '\n';
    dump(diags);
    return false;
}

const Function* findFunction(const Program& program, const std::string& name) {
    for (const auto& up : program.functions) {
        if (up && up->name == name) return up.get();
    }
    return nullptr;
}

bool hasOperatorCallExpr(const Expr* e, const std::string& needle = "$op$");
bool hasOperatorCallExpr(const Expr* e, const std::string& needle) {
    if (!e) return false;
    if (e->kind == Expr::Kind::Call && e->name.find(needle) != std::string::npos) return true;
    if (hasOperatorCallExpr(e->a.get(), needle) || hasOperatorCallExpr(e->b.get(), needle) ||
        hasOperatorCallExpr(e->c.get(), needle)) {
        return true;
    }
    for (const auto& arg : e->args) {
        if (hasOperatorCallExpr(arg.get(), needle)) return true;
    }
    for (const auto& arm : e->matchArms) {
        if (hasOperatorCallExpr(arm.guard.get(), needle) ||
            hasOperatorCallExpr(arm.body.get(), needle)) {
            return true;
        }
    }
    return false;
}

bool hasOperatorCallStmt(const Stmt* s, const std::string& needle = "$op$");
bool hasOperatorCallStmt(const Stmt* s, const std::string& needle) {
    if (!s) return false;
    if (hasOperatorCallExpr(s->expr.get(), needle)) return true;
    if (hasOperatorCallStmt(s->thenBranch.get(), needle) ||
        hasOperatorCallStmt(s->elseBranch.get(), needle)) {
        return true;
    }
    for (const auto& child : s->stmts) {
        if (hasOperatorCallStmt(child.get(), needle)) return true;
    }
    for (const auto& arm : s->arms) {
        if (hasOperatorCallExpr(arm.guard.get(), needle) ||
            hasOperatorCallStmt(arm.body.get(), needle)) {
            return true;
        }
    }
    return false;
}

bool hasRewrittenCompoundAssign(const Expr* e) {
    if (!e) return false;
    if (e->kind == Expr::Kind::Assign && e->op == TokenKind::Eq && e->b &&
        e->b->kind == Expr::Kind::Call &&
        e->b->name.find("$op$Add$") != std::string::npos) {
        return true;
    }
    if (hasRewrittenCompoundAssign(e->a.get()) || hasRewrittenCompoundAssign(e->b.get()) ||
        hasRewrittenCompoundAssign(e->c.get())) {
        return true;
    }
    for (const auto& arg : e->args) {
        if (hasRewrittenCompoundAssign(arg.get())) return true;
    }
    return false;
}

bool hasRewrittenCompoundAssignStmt(const Stmt* s) {
    if (!s) return false;
    if (hasRewrittenCompoundAssign(s->expr.get())) return true;
    if (hasRewrittenCompoundAssignStmt(s->thenBranch.get()) ||
        hasRewrittenCompoundAssignStmt(s->elseBranch.get())) {
        return true;
    }
    for (const auto& child : s->stmts) {
        if (hasRewrittenCompoundAssignStmt(child.get())) return true;
    }
    for (const auto& arm : s->arms) {
        if (hasRewrittenCompoundAssign(arm.guard.get()) ||
            hasRewrittenCompoundAssignStmt(arm.body.get())) {
            return true;
        }
    }
    return false;
}

bool hasSymbolContaining(const MachineModule& module, const std::string& needle) {
    for (const auto& symbol : module.symbols) {
        if (symbol.name.find(needle) != std::string::npos) return true;
    }
    return false;
}

std::vector<std::string> functionLinkNames(const Program& program) {
    std::vector<std::string> names;
    for (const auto& up : program.functions) {
        if (!up) continue;
        names.push_back(up->linkName());
    }
    return names;
}

const std::string allSelectors = R"(
public struct V { public i32 N; }
public V operator +(V a, V b) => V(a.N + b.N);
public V operator -(V a, V b) => V(a.N - b.N);
public V operator -(V a) => V(0 - a.N);
public V operator *(V a, V b) => V(a.N * b.N);
public V operator /(V a, V b) => V(a.N / b.N);
public V operator %(V a, V b) => V(a.N % b.N);
public bool operator ==(V a, V b) => a.N == b.N;
public bool operator !=(V a, V b) => a.N != b.N;
public bool operator <(V a, V b) => a.N < b.N;
public bool operator <=(V a, V b) => a.N <= b.N;
public bool operator >(V a, V b) => a.N > b.N;
public bool operator >=(V a, V b) => a.N >= b.N;
public V operator &(V a, V b) => V(a.N & b.N);
public V operator |(V a, V b) => V(a.N | b.N);
public V operator ^(V a, V b) => V(a.N ^ b.N);
public V operator <<(V a, V b) => V(a.N << b.N);
public V operator >>(V a, V b) => V(a.N >> b.N);
public bool operator !(V a) => a.N == 0;
public V operator ~(V a) => V(~a.N);
public i32 operator as(V a) => a.N;
public V operator as(i32 n) => V(n);
public i32 Main() => 0;
)";

}

int main() {
    {
        if (!expectClean("operator all selectors", allSelectors)) return 1;
        Diagnostics diags;
        Program program;
        analyzeSource(allSelectors, diags, program);
        if (diags.hasErrors() || program.operators.size() != 21) {
            std::cerr << "operator declaration metadata mismatch\n";
            dump(diags);
            return 1;
        }
        int synthetic = 0;
        std::set<std::string> links;
        for (const auto& up : program.functions) {
            if (!up) continue;
            if (up->name.starts_with("$op$")) {
                ++synthetic;
                if (!links.insert(up->linkName()).second) {
                    std::cerr << "duplicate operator symbol " << up->linkName() << '\n';
                    return 1;
                }
                if (up->isExport || up->isMethod || up->isExternal() || up->isGeneric()) {
                    std::cerr << "operator function must be internal concrete non-method\n";
                    return 1;
                }
            }
        }
        if (synthetic != 21) {
            std::cerr << "expected 21 synthetic operator functions, got " << synthetic << '\n';
            return 1;
        }
        Program second;
        analyzeSource(allSelectors, diags, second);
        if (diags.hasErrors() || functionLinkNames(program) != functionLinkNames(second)) {
            std::cerr << "operator symbols are not deterministic\n";
            return 1;
        }
        bool foundAdd = false;
        bool foundAs = false;
        for (const auto& name : links) {
            if (name.find("$op$Add$") != std::string::npos) foundAdd = true;
            if (name.find("$op$As$") != std::string::npos) foundAs = true;
        }
        if (!foundAdd || !foundAs) {
            std::cerr << "expected deterministic Add and As symbols\n";
            return 1;
        }
    }

    {
        const std::string sharedSource = R"(
public struct V { public i32 N; }
public V operator +(V a, V b) => V(a.N + b.N);
public V operator -(V a, V b) => V(a.N - b.N);
export public i32 Api(i32 x) {
    V a = V(x);
    V b = V(1);
    V c = a + b;
    return c.N;
}
)";
        for (auto target : {Target::LinuxX64, Target::WindowsX64}) {
            Diagnostics diags;
            Program program;
            analyzeSource(sharedSource, diags, program, true);
            if (diags.hasErrors()) {
                std::cerr << "shared operator source failed\n";
                dump(diags);
                return 1;
            }
            const MachineModule module = Codegen(program, diags, target, true).generate();
            if (diags.hasErrors() || module.exports.size() != 1 ||
                module.exports.front().name != "Api") {
                std::cerr << "shared operator export surface mismatch\n";
                dump(diags);
                return 1;
            }
            std::set<std::string> names;
            for (const auto& symbol : module.symbols) {
                if (!names.insert(symbol.name).second) {
                    std::cerr << "duplicate codegen symbol " << symbol.name << '\n';
                    return 1;
                }
                if (symbol.name == "Api") continue;
                if (symbol.name.find("$op$") != std::string::npos &&
                    symbol.name.find("Api") != std::string::npos) {
                    std::cerr << "operator symbol leaked into export name\n";
                    return 1;
                }
            }
            if (!hasSymbolContaining(module, "$op$Add$")) {
                std::cerr << "reachable operator symbol missing\n";
                return 1;
            }
            if (hasSymbolContaining(module, "$op$Sub$")) {
                std::cerr << "unused operator symbol emitted\n";
                return 1;
            }
        }
    }

    {
        const std::string source = R"(
public struct V { public i32 N; }
public bool operator ==(V a, V b) => a.N == b.N;
public i32 Main() {
    V a = V(1);
    V b = V(2);
    return a != b ? 42 : 1;
}
)";
        for (auto target : {Target::LinuxX64, Target::WindowsX64}) {
            Diagnostics diags;
            Program program;
            analyzeSource(source, diags, program);
            if (diags.hasErrors()) {
                std::cerr << "derived != source failed\n";
                dump(diags);
                return 1;
            }
            const Function* main = findFunction(program, "Main");
            if (!main || (!hasRewrittenCompoundAssignStmt(main->body.get()) &&
                             !hasOperatorCallStmt(main->body.get(), "$op$Eq$"))) {
                std::cerr << "derived != did not rewrite to Eq call\n";
                return 1;
            }
            const MachineModule module = Codegen(program, diags, target, false).generate();
            if (diags.hasErrors() || !hasSymbolContaining(module, "$op$Eq$") ||
                hasSymbolContaining(module, "$op$Ne$")) {
                std::cerr << "derived != codegen symbols mismatch\n";
                return 1;
            }
        }
    }

    {
        const std::string source = R"(
public struct V { public i32 N; }
public bool operator ==(V a, V b) => a.N == b.N;
public bool operator !=(V a, V b) => a.N != b.N;
public i32 Main() {
    V a = V(1);
    V b = V(2);
    return a != b ? 42 : 1;
}
)";
        Diagnostics diags;
        Program program;
        analyzeSource(source, diags, program);
        if (diags.hasErrors()) {
            std::cerr << "explicit != source failed\n";
            dump(diags);
            return 1;
        }
        const MachineModule module = Codegen(program, diags, Target::LinuxX64, false).generate();
        if (diags.hasErrors() || !hasSymbolContaining(module, "$op$Ne$") ||
            hasSymbolContaining(module, "$op$Eq$")) {
            std::cerr << "explicit != must use Ne directly\n";
            return 1;
        }
    }

    {
        const std::string source = R"(
public enum Color { Red, Green }
public bool operator ==(Color a, Color b) => false;
public i32 Main() {
    return Color.Red == Color.Red ? 42 : 1;
}
)";
        Diagnostics diags;
        Program program;
        analyzeSource(source, diags, program);
        if (diags.hasErrors()) {
            std::cerr << "scalar enum builtin precedence source failed\n";
            dump(diags);
            return 1;
        }
        const MachineModule module = Codegen(program, diags, Target::LinuxX64, false).generate();
        if (diags.hasErrors() || hasSymbolContaining(module, "$op$Eq$")) {
            std::cerr << "user == shadowed builtin scalar enum equality\n";
            return 1;
        }
    }

    {
        const std::string source = R"(
public struct V { public i32 N; public i32 Y; }
public V operator +(V a, V b) => V(a.N + b.N, a.Y + b.Y);
public i32 Main() {
    mut V v = V(1, 2);
    V b = V(3, 4);
    v += b;
    return 0;
}
)";
        Diagnostics diags;
        Program program;
        analyzeSource(source, diags, program);
        if (diags.hasErrors()) {
            std::cerr << "compound operator source failed\n";
            dump(diags);
            return 1;
        }
        const Function* main = findFunction(program, "Main");
        if (!main || !hasRewrittenCompoundAssignStmt(main->body.get())) {
            std::cerr << "compound assignment did not rewrite to Eq assign with operator call\n";
            return 1;
        }
    }

    {
        const std::string structField = R"(
public struct Inner { public i32 X; }
public struct Outer { public Inner In; }
public i32 Main() { mut Outer o = Outer(Inner(1)); o.In += Inner(2); return o.In.X; }
)";
        const std::string structFieldUnrelated = R"(
public struct Inner { public i32 X; }
public struct Outer { public Inner In; }
public struct Other { public i32 Y; }
public Other operator +(Other a, Other b) => Other(a.Y + b.Y);
public i32 Main() { mut Outer o = Outer(Inner(1)); o.In += Inner(2); return o.In.X; }
)";
        const std::string scalarEnumField = R"(
public enum Color { Red, Green }
public struct S { public Color C; }
public i32 Main() { mut S s = S(Color.Red); s.C += Color.Green; return 0; }
)";
        const std::string scalarEnumFieldUnrelated = R"(
public enum Color { Red, Green }
public struct Other { public i32 Y; }
public Other operator +(Other a, Other b) => Other(a.Y + b.Y);
public struct S { public Color C; }
public i32 Main() { mut S s = S(Color.Red); s.C += Color.Green; return 0; }
)";
        const std::string payloadEnumField = R"(
public enum Value { Empty, Data(i32) }
public struct S { public Value V; }
public i32 Main() { mut S s = S(Value.Empty); s.V += Value.Data(2); return 0; }
)";
        const std::string moveField = R"(
using std;
public struct Owned { public buffer Data; public i32 N; }
public struct Holder { public Owned O; }
public i32 Main() {
    mut Holder h = Holder(Owned(Buffer.New(1), 1));
    h.O += Owned(Buffer.New(1), 2);
    return 0;
}
)";
        const std::string impureField = R"(
public struct V { public i32 N; }
public struct I { public V W; }
public struct H { public [I; 2] Items; }
public i32 Main() { mut H h = H([I(V(1)), I(V(2))]); h.Items[0].W += V(3); return 0; }
)";
        const std::string structLocal = R"(
public struct V { public i32 N; }
public i32 Main() { mut V v = V(1); v += V(2); return v.N; }
)";
        const std::string scalarEnumLocal = R"(
public enum Color { Red, Green }
public i32 Main() { mut Color c = Color.Red; c += Color.Green; return 0; }
)";
        const std::string payloadEnumLocal = R"(
public enum Value { Empty, Data(i32) }
public i32 Main() { mut Value v = Value.Empty; v += Value.Data(2); return 0; }
)";
        const std::string moveLocal = R"(
using std;
public struct Owned { public buffer Data; public i32 N; }
public i32 Main() {
    mut Owned o = Owned(Buffer.New(1), 1);
    o += Owned(Buffer.New(1), 2);
    return 0;
}
)";
        const std::string structArray = R"(
public struct V { public i32 N; }
public i32 Main() { mut [V; 2] a = [V(1), V(2)]; a[0] += V(3); return 0; }
)";
        const std::string enumArray = R"(
public enum Color { Red, Green }
public i32 Main() { mut [Color; 2] a = [Color.Red, Color.Green]; a[0] += Color.Green; return 0; }
)";
        if (!expectCodeMessage("compound struct field without operator", structField, "E0323",
                               "compound assignment is not supported on fields") ||
            !expectCodeMessage("compound struct field with unrelated operator", structFieldUnrelated,
                               "E0323", "compound assignment is not supported on fields") ||
            !expectCodeMessage("compound scalar enum field without operator", scalarEnumField,
                               "E0323", "compound assignment is not supported on fields") ||
            !expectCodeMessage("compound scalar enum field with unrelated operator",
                               scalarEnumFieldUnrelated, "E0323",
                               "compound assignment is not supported on fields") ||
            !expectCodeMessage("compound payload enum field without operator", payloadEnumField,
                               "E0323", "compound assignment is not supported on fields") ||
            !expectCodeMessage("compound Move field without operator", moveField, "E0481",
                               "compound assignment requires a Copy value") ||
            !expectCodeMessage("compound impure field without operator", impureField, "E0481",
                               "compound assignment requires a pure field path rooted at a local, parameter, or 'this'") ||
            !expectCodeMessage("compound struct local without operator", structLocal, "E0323",
                               "compound assignment requires a numeric variable") ||
            !expectCodeMessage("compound scalar enum local without operator", scalarEnumLocal,
                               "E0323", "compound assignment requires a numeric variable") ||
            !expectCodeMessage("compound payload enum local without operator", payloadEnumLocal,
                               "E0323", "compound assignment requires a numeric variable") ||
            !expectCodeMessage("compound Move local without operator", moveLocal, "E0481",
                               "compound assignment requires a Copy value") ||
            !expectCodeMessage("compound struct array element without operator", structArray,
                               "E0323", "compound assignment requires a numeric array element") ||
            !expectCodeMessage("compound enum array element without operator", enumArray, "E0323",
                               "compound assignment requires a numeric array element")) {
            return 1;
        }
    }

    {
        const std::string structField = R"(
public struct V { public i32 N; }
public struct Holder { public V Item; }
public V operator +(V a, V b) => V(a.N + b.N);
public i32 Main() { mut Holder h = Holder(V(1)); h.Item += V(2); return h.Item.N; }
)";
        const std::string scalarEnumField = R"(
public enum Color { Red, Green, Blue }
public Color operator +(Color a, Color b) => Color.Blue;
public struct S { public Color C; }
public i32 Main() { mut S s = S(Color.Red); s.C += Color.Green; return 0; }
)";
        const std::string payloadEnumField = R"(
public enum Value { Empty, Data(i32) }
public Value operator +(Value a, Value b) => Value.Data(0);
public struct S { public Value V; }
public i32 Main() { mut S s = S(Value.Empty); s.V += Value.Data(2); return 0; }
)";
        for (const auto& [label, source] :
             std::vector<std::pair<std::string, std::string>>{
                 {"struct field", structField},
                 {"scalar enum field", scalarEnumField},
                 {"payload enum field", payloadEnumField}}) {
            Program program;
            if (!expectClean("compound " + label + " with matching operator", source, &program)) {
                return 1;
            }
            const Function* main = findFunction(program, "Main");
            if (!main || !hasRewrittenCompoundAssignStmt(main->body.get())) {
                std::cerr << "compound " << label
                          << " did not rewrite to Eq assign with operator call\n";
                return 1;
            }
        }
    }

    {
        const std::string types = R"(
namespace Types;
public struct V { public i32 N; }
)";
        const std::string libA = R"(
namespace A;
using Types;
public V operator +(V a, V b) => V(a.N + b.N);
public i32 operator as(V v) => v.N;
)";
        const std::string libB = R"(
namespace B;
using Types;
public V operator +(V a, V b) => V(a.N + b.N);
public i32 operator as(V v) => v.N;
)";
        const std::string mainUse = R"(
using Types;
using A;
public i32 Main() {
    V a = V(20);
    V b = V(22);
    V c = a + b;
    return c as i32;
}
)";
        Program imported;
        if (!expectMultiClean("imported operator and conversion", {types, libA, mainUse}, &imported)) {
            return 1;
        }
        Diagnostics diags;
        const MachineModule module = Codegen(imported, diags, Target::LinuxX64, false).generate();
        if (diags.hasErrors() || !hasSymbolContaining(module, "A.$op$Add$") ||
            !hasSymbolContaining(module, "A.$op$As$")) {
            std::cerr << "imported operator symbols missing\n";
            return 1;
        }
        const std::string mainAmbiguousOp = R"(
using Types;
using A;
using B;
public i32 Main() {
    V a = V(1);
    V b = V(2);
    V c = a + b;
    return c.N;
}
)";
        if (!expectMultiCode("ambiguous operator import", {types, libA, libB, mainAmbiguousOp},
                             "E0482")) {
            return 1;
        }
        const std::string mainBothConversions = R"(
using Types;
using A;
using B;
public i32 Main() {
    V v = V(1);
    return v as i32;
}
)";
        if (!expectMultiCode("ambiguous conversion import", {types, libA, libB, mainBothConversions},
                             "E0483")) {
            return 1;
        }
        const std::string privA = R"(
namespace PA;
using Types;
private V operator +(V a, V b) => V(a.N + b.N);
private i32 operator as(V v) => v.N;
)";
        const std::string mainPrivOp = R"(
using Types;
using PA;
public i32 Main() { V a = V(1); V b = V(2); V c = a + b; return c.N; }
)";
        if (!expectMultiCode("private imported operator", {types, privA, mainPrivOp}, "E0404")) {
            return 1;
        }
        const std::string mainPrivConv = R"(
using Types;
using PA;
public i32 Main() { V v = V(1); return v as i32; }
)";
        if (!expectMultiCode("private imported conversion", {types, privA, mainPrivConv},
                             "E0404")) {
            return 1;
        }
        const std::string arrayLibA = R"(
namespace AA;
using Types;
public bool operator ==(V a, V b) => a.N == b.N;
)";
        const std::string arrayLibB = R"(
namespace BB;
using Types;
public bool operator ==(V a, V b) => a.N == b.N;
)";
        const std::string mainArrayUse = R"(
using Types;
using AA;
public i32 Main() {
    [V; 2] a = [V(1), V(2)];
    [V; 2] b = [V(1), V(2)];
    return a == b ? 42 : 1;
}
)";
        Program importedArray;
        if (!expectMultiClean("imported operator array equality", {types, arrayLibA, mainArrayUse},
                              &importedArray)) {
            return 1;
        }
        {
            Diagnostics diags;
            const MachineModule module =
                Codegen(importedArray, diags, Target::LinuxX64, false).generate();
            if (diags.hasErrors() || !hasSymbolContaining(module, "AA.$op$Eq$")) {
                std::cerr << "imported operator array symbols missing\n";
                return 1;
            }
        }
        const std::string mainArrayAmbiguous = R"(
using Types;
using AA;
using BB;
public i32 Main() {
    [V; 2] a = [V(1), V(2)];
    [V; 2] b = [V(1), V(2)];
    return a == b ? 42 : 1;
}
)";
        if (!expectMultiCode("ambiguous operator array equality",
                             {types, arrayLibA, arrayLibB, mainArrayAmbiguous}, "E0482")) {
            return 1;
        }
        const std::string arrayPrivA = R"(
namespace PP;
using Types;
private bool operator ==(V a, V b) => a.N == b.N;
)";
        const std::string mainArrayPriv = R"(
using Types;
using PP;
public i32 Main() {
    [V; 2] a = [V(1), V(2)];
    [V; 2] b = [V(1), V(2)];
    return a == b ? 42 : 1;
}
)";
        if (!expectMultiCode("private imported operator array equality",
                             {types, arrayPrivA, mainArrayPriv}, "E0404")) {
            return 1;
        }
    }

    {
        const std::string source = R"(
public struct V { public i32 N; }
public bool operator ==(V a, V b) => a.N == b.N;
public bool operator !=(V a, V b) => a.N != b.N;
public i32 Main() {
    [V; 2] a = [V(1), V(2)];
    [V; 2] b = [V(1), V(3)];
    return a != b ? 42 : 1;
}
)";
        for (auto target : {Target::LinuxX64, Target::WindowsX64}) {
            Diagnostics diags;
            Program program;
            analyzeSource(source, diags, program);
            if (diags.hasErrors()) {
                std::cerr << "array explicit != source failed\n";
                dump(diags);
                return 1;
            }
            const MachineModule module = Codegen(program, diags, target, false).generate();
            if (diags.hasErrors() || !hasSymbolContaining(module, "$op$Ne$") ||
                hasSymbolContaining(module, "$op$Eq$")) {
                std::cerr << "array explicit != must use Ne directly\n";
                return 1;
            }
        }
    }

    {
        const std::string nestedEq = R"(
public struct Key { public i32 Id; public i32 Tag; }
public bool operator ==(Key a, Key b) => a.Id == b.Id;
public struct Outer { public Key K; public i32 X; }
public i32 Main() {
    Outer a = Outer(Key(1, 10), 5);
    Outer b = Outer(Key(1, 99), 5);
    return a == b ? 42 : 1;
}
)";
        const std::string nestedNe = R"(
public struct Key { public i32 A; public i32 B; }
public bool operator ==(Key a, Key b) => a.A == b.A && a.B == b.B;
public bool operator !=(Key a, Key b) => a.A != b.A;
public struct Outer { public Key K; public i32 X; }
public i32 Main() {
    Outer a = Outer(Key(1, 10), 5);
    Outer b = Outer(Key(1, 99), 5);
    return a != b ? 42 : 1;
}
)";
        const std::string nestedEqDerivedNe = R"(
public struct Key { public i32 A; public i32 B; }
public bool operator ==(Key a, Key b) => a.A == b.A && a.B == b.B;
public struct Outer { public Key K; public i32 X; }
public i32 Main() {
    Outer a = Outer(Key(1, 10), 5);
    Outer b = Outer(Key(1, 10), 6);
    return a != b ? 42 : 1;
}
)";
        const std::string onlyNeFieldEq = R"(
public struct Key { public i32 A; public i32 B; }
public bool operator !=(Key a, Key b) => a.A != b.A;
public struct Outer { public Key K; public i32 X; }
public i32 Main() {
    Outer a = Outer(Key(1, 10), 5);
    Outer b = Outer(Key(1, 99), 5);
    return a == b ? 42 : 1;
}
)";
        for (auto target : {Target::LinuxX64, Target::WindowsX64}) {
            Diagnostics diags;
            Program program;
            analyzeSource(nestedEq, diags, program);
            if (diags.hasErrors()) {
                std::cerr << "nested field operator source failed\n";
                dump(diags);
                return 1;
            }
            MachineModule module = Codegen(program, diags, target, false).generate();
            if (diags.hasErrors() || !hasSymbolContaining(module, "$op$Eq$") ||
                hasSymbolContaining(module, "$op$Ne$")) {
                std::cerr << "nested field equality must call Eq\n";
                return 1;
            }

            Diagnostics neDiags;
            Program neProgram;
            analyzeSource(nestedNe, neDiags, neProgram);
            if (neDiags.hasErrors()) {
                std::cerr << "nested field explicit != source failed\n";
                dump(neDiags);
                return 1;
            }
            module = Codegen(neProgram, neDiags, target, false).generate();
            if (neDiags.hasErrors() || !hasSymbolContaining(module, "$op$Ne$") ||
                hasSymbolContaining(module, "$op$Eq$")) {
                std::cerr << "nested field structural != must use explicit Ne\n";
                return 1;
            }

            Diagnostics derivedDiags;
            Program derivedProgram;
            analyzeSource(nestedEqDerivedNe, derivedDiags, derivedProgram);
            if (derivedDiags.hasErrors()) {
                std::cerr << "nested field Eq-only source failed\n";
                dump(derivedDiags);
                return 1;
            }
            module = Codegen(derivedProgram, derivedDiags, target, false).generate();
            if (derivedDiags.hasErrors() || !hasSymbolContaining(module, "$op$Eq$") ||
                hasSymbolContaining(module, "$op$Ne$")) {
                std::cerr << "nested field structural != must use Eq when Ne is absent\n";
                return 1;
            }

            Diagnostics onlyNeDiags;
            Program onlyNeProgram;
            analyzeSource(onlyNeFieldEq, onlyNeDiags, onlyNeProgram);
            if (onlyNeDiags.hasErrors()) {
                std::cerr << "only-Ne field source failed\n";
                dump(onlyNeDiags);
                return 1;
            }
            module = Codegen(onlyNeProgram, onlyNeDiags, target, false).generate();
            if (onlyNeDiags.hasErrors() || hasSymbolContaining(module, "$op$")) {
                std::cerr << "outer == with only field Ne must compare fields structurally\n";
                return 1;
            }
        }
    }

    {
        const std::string types = R"(
namespace Types;
public struct Key { public i32 Id; public i32 Tag; }
public struct Outer { public Key K; public i32 X; }
)";
        const std::string libA = R"(
namespace AA;
using Types;
public bool operator ==(Key a, Key b) => a.Id == b.Id;
)";
        const std::string libB = R"(
namespace BB;
using Types;
public bool operator ==(Key a, Key b) => a.Id == b.Id;
)";
        const std::string privA = R"(
namespace PP;
using Types;
private bool operator ==(Key a, Key b) => a.Id == b.Id;
)";
        const std::string mainUse = R"(
using Types;
using AA;
public i32 Main() {
    Outer a = Outer(Key(1, 10), 5);
    Outer b = Outer(Key(1, 99), 5);
    return a == b ? 42 : 1;
}
)";
        Program imported;
        if (!expectMultiClean("imported nested field operator equality",
                              {types, libA, mainUse}, &imported)) {
            return 1;
        }
        {
            Diagnostics diags;
            const MachineModule module =
                Codegen(imported, diags, Target::LinuxX64, false).generate();
            if (diags.hasErrors() || !hasSymbolContaining(module, "AA.$op$Eq$")) {
                std::cerr << "imported nested field operator symbol missing\n";
                return 1;
            }
        }
        const std::string mainAmbiguous = R"(
using Types;
using AA;
using BB;
public i32 Main() {
    Outer a = Outer(Key(1, 10), 5);
    Outer b = Outer(Key(1, 99), 5);
    return a == b ? 42 : 1;
}
)";
        if (!expectMultiCode("ambiguous nested field operator equality",
                             {types, libA, libB, mainAmbiguous}, "E0482")) {
            return 1;
        }
        const std::string mainPriv = R"(
using Types;
using PP;
public i32 Main() {
    Outer a = Outer(Key(1, 10), 5);
    Outer b = Outer(Key(1, 99), 5);
    return a == b ? 42 : 1;
}
)";
        if (!expectMultiCode("private nested field operator equality",
                             {types, privA, mainPriv}, "E0404")) {
            return 1;
        }
    }

    if (!expectClean("structural struct equality fallback",
                     "public struct P { public i32 X; public str S; } "
                     "public i32 Main() { P a = P(1, \"x\"); P b = P(1, \"x\"); "
                     "return a == b && a != P(2, \"y\") ? 42 : 1; }") ||
        !expectCode("move struct equality rejected",
                    "using std; public struct P { public buffer B; } "
                    "public i32 Main() { P a = P(Buffer.New(1)); P b = P(Buffer.New(2)); "
                    "return a == b ? 1 : 0; }", "E0703") ||
        !expectCode("delegate field structural equality rejected",
                    "public delegate i32 D(i32 x); public struct P { public i32 X; public D Cb; } "
                    "public i32 Inc(i32 x) => x + 1; public i32 Main() { "
                    "P a = P(1, Inc); P b = P(1, Inc); return a == b ? 1 : 0; }", "E0313")) {
        return 1;
    }

    const std::vector<std::pair<std::string, std::string>> syntaxDiagnostics = {
        {"export modifier",
         "export public V operator +(V a, V b) => a; public struct V { public i32 N; } public i32 Main() => 0;"},
        {"static modifier",
         "public static V operator +(V a, V b) => a; public struct V { public i32 N; } public i32 Main() => 0;"},
        {"unsafe modifier",
         "public unsafe V operator +(V a, V b) => a; public struct V { public i32 N; } public i32 Main() => 0;"},
        {"mut modifier",
         "public mut V operator +(V a, V b) => a; public struct V { public i32 N; } public i32 Main() => 0;"},
        {"generic operator",
         "public V operator +<T>(V a, V b) => a; public struct V { public i32 N; } public i32 Main() => 0;"},
        {"invalid selector",
         "public V operator &&(V a, V b) => a; public struct V { public i32 N; } public i32 Main() => 0;"},
        {"unary plus",
         "public V operator +(V a) => a; public struct V { public i32 N; } public i32 Main() => 0;"},
        {"bad arity",
         "public V operator +(V a, V b, V c) => a; public struct V { public i32 N; } public i32 Main() => 0;"},
        {"missing body",
         "public V operator +(V a, V b); public struct V { public i32 N; } public i32 Main() => 0;"},
        {"ref parameter",
         "public V operator +(ref V a, V b) => a; public struct V { public i32 N; } public i32 Main() => 0;"},
        {"mut parameter",
         "public V operator +(mut V a, V b) => a; public struct V { public i32 N; } public i32 Main() => 0;"},
        {"void parameter",
         "public V operator +(void a, V b) => b; public struct V { public i32 N; } public i32 Main() => 0;"},
        {"buffer parameter",
         "public V operator +(buffer a, V b) => b; public struct V { public i32 N; } public i32 Main() => 0;"},
        {"array parameter",
         "public V operator +([i32; 2] a, V b) => b; public struct V { public i32 N; } public i32 Main() => 0;"},
        {"delegate parameter",
         "public delegate i32 D(i32 x); public V operator +(D a, V b) => b; public struct V { public i32 N; } public i32 Main() => 0;"},
        {"void return",
         "public void operator +(V a, V b) {} public struct V { public i32 N; } public i32 Main() => 0;"},
        {"buffer return",
         "public buffer operator +(V a, V b) => a; public struct V { public i32 N; } public i32 Main() => 0;"},
        {"comparison return",
         "public i32 operator <(V a, V b) => 0; public struct V { public i32 N; } public i32 Main() => 0;"},
        {"nested function operator",
         "public struct V { public i32 N; } public i32 Main() { V operator +(V a, V b) => a; return 0; }"},
        {"nested struct operator",
         "public struct V { public i32 N; } public struct S { public V operator +(V a, V b) => a; } public i32 Main() => 0;"},
        {"nested enum operator",
         "public struct V { public i32 N; } public enum E { A, public V operator +(V a, V b) => a } public i32 Main() => 0;"},
    };
    for (const auto& [label, source] : syntaxDiagnostics) {
        if (!expectCode(label, source, "E0480")) return 1;
    }

    const std::vector<std::pair<std::string, std::string>> eligibilityDiagnostics = {
        {"binary no nominal",
         "public i32 operator +(i32 a, i32 b) => a + b; public i32 Main() => 0;"},
        {"unary no nominal",
         "public i32 operator -(i32 a) => -a; public i32 Main() => 0;"},
        {"comparison no nominal",
         "public bool operator <(i32 a, i32 b) => a < b; public i32 Main() => 0;"},
        {"conversion both builtin",
         "public i32 operator as(bool b) => 0; public i32 Main() => 0;"},
        {"conversion buffer target",
         "public struct V { public i32 N; } public buffer operator as(V v) => v; public i32 Main() => 0;"},
        {"conversion buffer source",
         "public struct V { public i32 N; } public i32 operator as(buffer b) => 0; public i32 Main() => 0;"},
        {"compound non-Copy",
         "using std; public struct V { public buffer B; public i32 N; } public V operator +(V a, V b) => a; public i32 Main() { mut V v = V(Buffer.New(1), 1); v += V(Buffer.New(1), 2); return 0; }"},
        {"compound wrong result",
         "public struct V { public i32 N; } public i32 operator +(V a, V b) => a.N + b.N; public i32 Main() { mut V v = V(1); v += V(2); return 0; }"},
        {"compound impure path",
         "public struct V { public i32 N; } public struct I { public V W; } public struct H { public [I; 2] Items; } public V operator +(V a, V b) => a; public i32 Main() { mut H h = H([I(V(1)), I(V(2))]); h.Items[0].W += V(3); return 0; }"},
    };
    for (const auto& [label, source] : eligibilityDiagnostics) {
        const std::string code = label == "compound wrong result" ? "E0310" : "E0481";
        if (!expectCode(label, source, code)) return 1;
    }

    if (!expectCode("duplicate operator",
                    "public struct V { public i32 N; } public V operator +(V a, V b) => a; "
                    "public V operator +(V a, V b) => b; public i32 Main() => 0;",
                    "E0482") ||
        !expectCode("conflicting return operator",
                    "public struct V { public i32 N; } public V operator +(V a, V b) => a; "
                    "public i32 operator +(V a, V b) => 0; public i32 Main() => 0;",
                    "E0482") ||
        !expectCode("missing conversion keeps E0315",
                    "public struct V { public i32 N; } public i32 operator as(V v) => v.N; "
                    "public i32 Main() { V v = V(0); bool b = v as bool; return 0; }",
                    "E0315")) {
        return 1;
    }

    return 0;
}
