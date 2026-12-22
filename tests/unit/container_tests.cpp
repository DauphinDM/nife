#include "codegen/codegen.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "frontend/sema.h"
#include "machine/module.h"

#include <iostream>

using namespace nife;

int main() {
    const std::string source = R"(
using std;
export public i32 Api(i32 n) {
    mut buffer bytes = Buffer.New(Buffer.SizeOf::<i32>());
    unsafe {
        Buffer.Store::<i32>(ref bytes, 0, n);
        return Buffer.Load::<i32>(in bytes, 0);
    }
}
)";
    for (auto target : {Target::LinuxX64, Target::WindowsX64}) {
        Diagnostics d;
        Lexer lexer(source, d);
        Parser parser(lexer.lex(), d);
        Program program = parser.parse();
        Sema sema(program, d, true);
        sema.analyze();
        if (d.hasErrors()) {
            for (const auto& item : d.items()) std::cerr << item.message << '\n';
            return 1;
        }
        auto module = Codegen(program, d, target, true).generate();
        if (d.hasErrors() || module.exports.size() != 1 || module.exports.front().name != "Api") return 2;
        bool bounds = false;
        for (const auto& symbol : module.symbols) {
            if (symbol.name == "$Buffer.BoundsFail") bounds = true;
            if (symbol.name == "$Buffer.Load" || symbol.name == "$Buffer.Store" ||
                symbol.name == "$Buffer.SizeOf") return 3;
        }
        if (!bounds) return 4;
    }
}
