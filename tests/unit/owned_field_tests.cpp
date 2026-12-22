#include "codegen/abi.h"
#include "codegen/codegen.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "frontend/sema.h"
#include "machine/module.h"

#include <iostream>
#include <string>
#include <string_view>

using namespace nife;

int main() {
    const std::string source = R"(
public struct Cell { public buffer Data; }
public struct Outer { public Cell Item; }
public struct Plain { public i64 Value; }
private Outer Pass(Outer item) => item;
private void Release([Outer; 100000] items) { drop items; }
public i32 Main() => 0;
)";
    Diagnostics diags;
    Lexer lexer(source, diags);
    Parser parser(lexer.lex(), diags);
    Program p = parser.parse();
    if (!diags.hasErrors()) {
        Sema sema(p, diags, false);
        sema.analyze();
    }
    if (diags.hasErrors() || p.structs.size() != 3) {
        for (const auto& d : diags.items()) std::cerr << d.code << ": " << d.message << '\n';
        return 1;
    }
    for (const auto& decl : p.structs) {
        const auto type = Type::structType(decl->id);
        const auto arrayType = Type::arrayType(type, 2);
        const auto sysv = abi::classifySysV(type, p);
        const auto win = abi::classifyWindows(type, p);
        const auto arraySysV = abi::classifySysV(arrayType, p);
        const auto arrayWin = abi::classifyWindows(arrayType, p);
        const bool owned = decl->name != "Plain";
        if (p.isMove(type) != owned || p.isMove(Type::arrayType(type, 100000)) != owned ||
            sysv.size != 8 || win.size != 8 || sysv.inMemory() != owned ||
            win.direct == owned || win.byReference != owned || win.sret != owned ||
            arraySysV.size != 16 || arrayWin.size != 16 || !arraySysV.inMemory() ||
            arrayWin.direct || !arrayWin.byReference || !arrayWin.sret) {
            std::cerr << "Unexpected ownership or aggregate ABI for " << decl->name << '\n';
            return 1;
        }
    }
    {
        Diagnostics dropDiags;
        const std::string dropSource =
            "public struct Cell { public buffer Data; public void Bad() { drop this.Data; } } "
            "public void Main() {}";
        Lexer dropLexer(dropSource, dropDiags);
        Parser dropParser(dropLexer.lex(), dropDiags);
        Program dropProgram = dropParser.parse();
        if (!dropDiags.hasErrors()) {
            Sema dropSema(dropProgram, dropDiags, false);
            dropSema.analyze();
        }
        bool sawFieldDrop = false;
        for (const auto& d : dropDiags.items()) {
            if (d.code == "E0704") sawFieldDrop = true;
        }
        if (!sawFieldDrop) {
            std::cerr << "drop this.Field did not report E0704\n";
            return 1;
        }
    }
    const auto generate = [&](const std::string& text, bool shared) {
        Diagnostics d;
        Lexer l(text, d);
        Parser pr(l.lex(), d);
        Program prog = pr.parse();
        if (!d.hasErrors()) {
            Sema sema(prog, d, false);
            sema.analyze();
        }
        if (d.hasErrors()) {
            for (const auto& item : d.items()) std::cerr << item.code << ": " << item.message << '\n';
            return MachineModule{};
        }
        return Codegen(prog, d, Target::LinuxX64, shared).generate();
    };
    const auto copyModule = generate("public i32 Main() => 0;", false);
    for (const auto& symbol : copyModule.symbols) {
        if (symbol.name.find("$Drop:") != std::string::npos) {
            std::cerr << "Unused drop helper emitted\n";
            return 1;
        }
    }
    const auto ownedModule = generate(
        "using std;\n"
        "public struct Cell { public buffer Data; }\n"
        "export public i32 Api(i32 n) { Cell value = Cell(Buffer.New(n)); drop value; return n; }\n"
        "public i32 Main() => 0;",
        true);
    bool helperEmitted = false;
    for (const auto& symbol : ownedModule.symbols) {
        if (symbol.name.find("$Drop:") != std::string::npos) helperEmitted = true;
    }
    if (!helperEmitted || ownedModule.exports.size() != 1 || ownedModule.exports[0].name != "Api") {
        std::cerr << "Internal drop helper/export boundary mismatch\n";
        return 1;
    }
    return 0;
}
