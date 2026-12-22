#pragma once

#include "codegen/target.h"
#include "codegen/x64.h"
#include "frontend/ast.h"
#include "machine/module.h"
#include "support/diagnostics.h"

#include <unordered_map>

namespace nife {

class Codegen {
public:
    Codegen(const Program& program, Diagnostics& diagnostics, Target target, bool shared = false);

    MachineModule generate();

private:
    void emitDropHelper(x64::Assembler& a, const Type& type);
    void emitDropAtAddress(x64::Assembler& a, const Type& type, x64::Reg base);
    std::string dropSymbol(const Type& type) const;

    const Program& program_;
    Diagnostics& diags_;
    Target target_;
    bool shared_ = false;
    std::unordered_map<std::string, Type> dropTypes_;
};

}
