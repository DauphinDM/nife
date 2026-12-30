#include "codegen/abi.h"
#include "codegen/codegen.h"
#include "codegen/x64.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "frontend/sema.h"
#include "machine/module.h"

#include <algorithm>
#include <iostream>
#include <set>
#include <string>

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
        !expectCode("delegate generic decl",
                    "public delegate i32 D<T>(i32 x); public i32 Main() => 0;", "E0700") ||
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

    return 0;
}
