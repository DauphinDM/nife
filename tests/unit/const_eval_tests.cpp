#include "codegen/codegen.h"
#include "frontend/const_eval.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "frontend/sema.h"
#include "machine/module.h"

#include <bit>
#include <iostream>
#include <string>
#include <vector>

using namespace nife;

namespace {

Program parseAll(const std::vector<std::string>& sources, Diagnostics& diags) {
    Program program;
    for (const auto& source : sources) {
        Lexer lexer(source, diags);
        Parser parser(lexer.lex(), diags);
        Program file = parser.parse();
        for (auto& def : file.structs) program.structs.push_back(std::move(def));
        for (auto& def : file.enums) program.enums.push_back(std::move(def));
        for (auto& fn : file.functions) program.functions.push_back(std::move(fn));
        for (auto& decl : file.constants) program.constants.push_back(std::move(decl));
        for (auto& def : file.interfaces) program.interfaces.push_back(std::move(def));
        for (auto& def : file.impls) program.impls.push_back(std::move(def));
        for (auto& def : file.structTemplates) program.structTemplates.push_back(std::move(def));
        for (auto& def : file.enumTemplates) program.enumTemplates.push_back(std::move(def));
        for (auto& fn : file.functionTemplates) program.functionTemplates.push_back(std::move(fn));
    }
    return program;
}

bool analyze(const std::vector<std::string>& sources, Diagnostics& diags, Program& program,
             bool shared = false) {
    program = parseAll(sources, diags);
    if (!diags.hasErrors()) {
        Sema sema(program, diags, shared);
        sema.analyze();
    }
    return !diags.hasErrors();
}

bool hasCode(const Diagnostics& diags, const std::string& code) {
    for (const auto& item : diags.items()) {
        if (item.code == code) return true;
    }
    return false;
}

void dumpDiagnostics(const Diagnostics& diags) {
    for (const auto& item : diags.items()) {
        std::cerr << item.code << ": " << item.message << '\n';
    }
}

int findConstant(const Program& program, const std::string& name) {
    for (const auto& decl : program.constants) {
        if (decl && decl->name == name) return decl->id;
    }
    return -1;
}

bool expectDiagnostic(const std::string& label, const std::vector<std::string>& sources,
                      const std::string& code, bool shared = false) {
    Diagnostics diags;
    Program program;
    analyze(sources, diags, program, shared);
    if (!hasCode(diags, code)) {
        std::cerr << label << ": expected " << code << '\n';
        dumpDiagnostics(diags);
        return false;
    }
    return true;
}

}

int main() {
    {
        Diagnostics diags;
        Program program;
        const std::string source = R"(
namespace C;
public const i32 I = 42;
public const i64 Big = 5000000000;
public const u32 Mask = 0xF0F0F0F0;
public const u64 Max = 0 - 1;
public const f32 F32 = 1.5;
public const f64 Tau = 3.141592653589793;
public const bool Flag = true && !false;
public const str Name = "Nife";
public const i32 Wrap = 0x7FFFFFFF + 1;
public const i32 Shr = (-8) >> 1;
public const u32 Shl = 1 << 31;
public const i32 Tern = Flag ? 7 : 9;
public const i32 Neg = (-40) / 3;
public const i32 Mod = (-40) % 3;
public const f64 Half = F32 as f64;
public const i32 FtoI = (-3.99) as i32;
public const u32 FtoU = 4294967296.0 as u32;
public const i32 Fwd = Later + 1;
private const i32 Later = 8;
public const str Eq = Name == "Nife" ? "yes" : "no";
public i32 Main() => I;
)";
        if (!analyze({source}, diags, program)) {
            std::cerr << "valid constants failed\n";
            dumpDiagnostics(diags);
            return 1;
        }
        Diagnostics evalDiags;
        ConstEvaluator evaluator(
            program, evalDiags,
            [](Type type, const std::string&, const std::vector<UsingDecl>&, SourceLoc) {
                return type;
            });
        evaluator.prepare();
        evaluator.evaluateAll();
        if (evalDiags.hasErrors()) {
            std::cerr << "evaluator failed\n";
            dumpDiagnostics(evalDiags);
            return 1;
        }
        const auto checkInt = [&](const std::string& name, Type type, std::uint64_t bits) {
            const int id = findConstant(program, name);
            const ConstValue& value = evaluator.value(id);
            if (id < 0 || value.type != type || value.bits != bits) {
                std::cerr << "bad constant value for " << name << '\n';
                return false;
            }
            return true;
        };
        if (!checkInt("I", Type::I32, 42) || !checkInt("Big", Type::I64, 5000000000ULL) ||
            !checkInt("Mask", Type::U32, 0xF0F0F0F0ULL) ||
            !checkInt("Max", Type::U64, 0xFFFFFFFFFFFFFFFFULL) ||
            !checkInt("Wrap", Type::I32, 0x80000000ULL) ||
            !checkInt("Shr", Type::I32, 0xFFFFFFFCULL) ||
            !checkInt("Shl", Type::U32, 0x80000000ULL) ||
            !checkInt("Tern", Type::I32, 7) ||
            !checkInt("Neg", Type::I32, static_cast<std::uint32_t>(-13)) ||
            !checkInt("Mod", Type::I32, static_cast<std::uint32_t>(-1)) ||
            !checkInt("FtoI", Type::I32, static_cast<std::uint32_t>(-3)) ||
            !checkInt("FtoU", Type::U32, 0xFFFFFFFFULL) ||
            !checkInt("Fwd", Type::I32, 9)) {
            return 1;
        }
        const int flagId = findConstant(program, "Flag");
        const int f32Id = findConstant(program, "F32");
        const int tauId = findConstant(program, "Tau");
        const int halfId = findConstant(program, "Half");
        const int nameId = findConstant(program, "Name");
        const int eqId = findConstant(program, "Eq");
        if (!evaluator.hasValue(flagId) || evaluator.value(flagId).bits != 1 ||
            evaluator.value(f32Id).bits != std::bit_cast<std::uint32_t>(1.5f) ||
            evaluator.value(tauId).bits != std::bit_cast<std::uint64_t>(3.141592653589793) ||
            evaluator.value(halfId).bits != std::bit_cast<std::uint64_t>(1.5) ||
            evaluator.value(nameId).text != "Nife" || evaluator.value(eqId).text != "yes") {
            std::cerr << "bad non-integer constant value\n";
            return 1;
        }
    }

    {
        Diagnostics diags;
        Program program;
        const std::vector<std::string> sources = {
            "namespace Lib;\n"
            "public const i32 Pub = 3;\n"
            "private const i32 Priv = 4;\n"
            "public const str Tag = \"tag\";\n",
            "using std;\nusing Lib;\n"
            "public i32 Main() => Lib.Pub + Pub + Buffer.SizeOf::<i32>() - 4 == 6 && Tag == \"tag\" ? 42 : 1;\n"
        };
        if (!analyze(sources, diags, program)) {
            std::cerr << "cross-file public constants failed\n";
            dumpDiagnostics(diags);
            return 1;
        }
    }

    {
        Diagnostics localDiags;
        Program localProgram;
        if (!analyze({"public i32 Main() { const i32 N = 2; mut [i32; N] a = [1; N]; const i32 M = N * 2; return a[0] + M == 5 ? 42 : 1; }"},
                     localDiags, localProgram)) {
            std::cerr << "local constants failed\n";
            dumpDiagnostics(localDiags);
            return 1;
        }
    }
    if (!expectDiagnostic("local nonconstant initializer",
                          {"public i32 Main() { i32 x = 1; const i32 X = x; return X; }"},
                          "E0461") ||
        !expectDiagnostic("export modifier",
                          {"export const i32 A = 1; public i32 Main() => A;"}, "E0460") ||
        !expectDiagnostic("missing initializer",
                          {"const i32 A; public i32 Main() => 0;"}, "E0460") ||
        !expectDiagnostic("call initializer",
                          {"private i32 F() => 1; const i32 A = F(); public i32 Main() => A;"},
                          "E0461") ||
        !expectDiagnostic("non-constant symbol",
                          {"private i32 F() => 1; const i32 A = F; public i32 Main() => A;"},
                          "E0461") ||
        !expectDiagnostic("member initializer",
                          {"const i32 A = 1; const i32 B = A.X; public i32 Main() => B;"},
                          "E0461") ||
        !expectDiagnostic("division by zero",
                          {"const i32 A = 1 / 0; public i32 Main() => A;"}, "E0462") ||
        !expectDiagnostic("signed minimum division",
                          {"const i32 A = (-2147483648) / (-1); public i32 Main() => A;"},
                          "E0462") ||
        !expectDiagnostic("buffer constant type",
                          {"const buffer B = Buffer.New(1); public i32 Main() => 0;"}, "E0463") ||
        !expectDiagnostic("struct constant type",
                          {"public struct P { public i32 X; } const P p = P(1); "
                           "public i32 Main() => 0;"},
                          "E0463") ||
        !expectDiagnostic("duplicate constant",
                          {"const i32 A = 1; const i32 A = 2; public i32 Main() => A;"},
                          "E0464") ||
        !expectDiagnostic("function conflict",
                          {"const i32 F = 1; private i32 F() => 2; public i32 Main() => F;"},
                          "E0464") ||
        !expectDiagnostic("unknown qualified constant",
                          {"namespace Lib; public i32 Main() => Lib.Missing;"}, "E0465") ||
        !expectDiagnostic("private cross-file constant",
                          {"namespace Lib;\nprivate const i32 Priv = 4;\n",
                           "using Lib;\npublic i32 Main() => Lib.Priv;\n"},
                          "E0465") ||
        !expectDiagnostic("private bare using constant",
                          {"namespace Lib;\nprivate const i32 Priv = 4;\n",
                           "using Lib;\npublic i32 Main() => Priv;\n"},
                          "E0465") ||
        !expectDiagnostic("ambiguous imported constant",
                          {"namespace A;\npublic const i32 X = 1;\n",
                           "namespace B;\npublic const i32 X = 2;\n",
                           "using A;\nusing B;\npublic i32 Main() => X;\n"},
                          "E0332") ||
        !expectDiagnostic("cyclic constants",
                          {"const i32 A = B + 1; const i32 B = A + 1; public i32 Main() => A;"},
                          "E0466") ||
        !expectDiagnostic("self-referential constant",
                          {"const i32 A = A + 1; public i32 Main() => A;"}, "E0466") ||
        !expectDiagnostic("assign constant",
                          {"const i32 A = 1; public i32 Main() { A = 2; return 0; }"},
                          "E0467") ||
        !expectDiagnostic("borrow constant",
                          {"const i32 A = 1; private i32 Take(in i32 x) => x; "
                           "public i32 Main() => Take(A);"},
                          "E0467") ||
        !expectDiagnostic("drop constant",
                          {"const i32 A = 1; public i32 Main() { drop A; return 0; }"},
                          "E0467") ||
        !expectDiagnostic("constant type mismatch",
                          {"const i64 A = 1; const i32 B = A; public i32 Main() => B;"},
                          "E0310") ||
        !expectDiagnostic("constant invalid cast",
                          {"const i32 A = true as i32; public i32 Main() => A;"}, "E0315")) {
        return 1;
    }

    {
        Diagnostics diagsA;
        Diagnostics diagsB;
        Program withConst;
        Program literal;
        if (!analyze({"const i32 SecretConstant = 42; public i32 Main() => SecretConstant;"},
                     diagsA, withConst) ||
            !analyze({"public i32 Main() => 42;"}, diagsB, literal)) {
            std::cerr << "codegen audit source failed\n";
            dumpDiagnostics(diagsA);
            dumpDiagnostics(diagsB);
            return 1;
        }
        for (auto target : {Target::LinuxX64, Target::WindowsX64}) {
            const auto moduleA = Codegen(withConst, diagsA, target, false).generate();
            const auto moduleB = Codegen(literal, diagsB, target, false).generate();
            if (diagsA.hasErrors() || diagsB.hasErrors() || moduleA.text != moduleB.text ||
                moduleA.data != moduleB.data) {
                std::cerr << "constant codegen differs from literal\n";
                return 1;
            }
            for (const auto& symbol : moduleA.symbols) {
                if (symbol.name.find("SecretConstant") != std::string::npos) {
                    std::cerr << "constant emitted a symbol\n";
                    return 1;
                }
            }
        }
    }

    {
        Diagnostics diags;
        Program program;
        if (!analyze({"const i32 SecretConstant = 42; "
                      "export public i32 Api() => SecretConstant; public i32 Main() => 0;"},
                     diags, program, true)) {
            std::cerr << "shared constant source failed\n";
            dumpDiagnostics(diags);
            return 1;
        }
        for (auto target : {Target::LinuxX64, Target::WindowsX64}) {
            const auto module = Codegen(program, diags, target, true).generate();
            if (diags.hasErrors() || module.exports.size() != 1 ||
                module.exports.front().name != "Api") {
                std::cerr << "shared constant export mismatch\n";
                return 1;
            }
            for (const auto& symbol : module.symbols) {
                if (symbol.name.find("SecretConstant") != std::string::npos) {
                    std::cerr << "shared constant emitted a symbol\n";
                    return 1;
                }
            }
        }
    }

    return 0;
}
