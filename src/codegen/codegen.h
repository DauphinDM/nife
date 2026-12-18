#pragma once

#include "codegen/target.h"
#include "frontend/ast.h"
#include "machine/module.h"
#include "support/diagnostics.h"

namespace nife {

class Codegen {
public:
    Codegen(const Program& program, Diagnostics& diagnostics, Target target, bool shared = false);

    MachineModule generate();

private:
    const Program& program_;
    Diagnostics& diags_;
    Target target_;
    bool shared_ = false;
};

}
