#include "codegen/runtime.h"

namespace nife {

bool emitMath(x64::Assembler& a, Target target, std::string_view symbol) {
    using enum x64::Reg;
    if (symbol == "$F32.Bits") {
        a.code.insert(a.code.end(), {0x66, 0x0F, 0x7E, 0xC0});
        a.ret();
    } else if (symbol == "$F64.Bits") {
        a.code.insert(a.code.end(), {0x66, 0x48, 0x0F, 0x7E, 0xC0});
        a.ret();
    } else if (symbol == "$F32.FromBits") {
        a.movRr(RAX, argReg(target, 0), false);
        a.code.insert(a.code.end(), {0x66, 0x0F, 0x6E, 0xC0});
        a.ret();
    } else if (symbol == "$F64.FromBits") {
        a.movRr(RAX, argReg(target, 0), true);
        a.code.insert(a.code.end(), {0x66, 0x48, 0x0F, 0x6E, 0xC0});
        a.ret();
    } else {
        return false;
    }
    return true;
}

}
