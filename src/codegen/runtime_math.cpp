#include "codegen/runtime.h"

namespace nife {

bool emitMath(x64::Assembler& a, Target target, std::string_view symbol) {
    using enum x64::Reg;
    if (symbol == "$U32.Bswap") {
        a.movRr(RAX, argReg(target, 0), false);
        a.bswap(RAX, false);
    } else if (symbol == "$U64.Bswap") {
        a.movRr(RAX, argReg(target, 0), true);
        a.bswap(RAX, true);
    } else if (symbol == "$F32.Bits") {
        a.code.insert(a.code.end(), {0x66, 0x0F, 0x7E, 0xC0});
    } else if (symbol == "$F64.Bits") {
        a.code.insert(a.code.end(), {0x66, 0x48, 0x0F, 0x7E, 0xC0});
    } else if (symbol == "$F32.FromBits") {
        a.movRr(RAX, argReg(target, 0), false);
        a.code.insert(a.code.end(), {0x66, 0x0F, 0x6E, 0xC0});
    } else if (symbol == "$F64.FromBits") {
        a.movRr(RAX, argReg(target, 0), true);
        a.code.insert(a.code.end(), {0x66, 0x48, 0x0F, 0x6E, 0xC0});
    } else if (symbol == "$F64.Abs") {
        a.code.insert(a.code.end(), {0x66, 0x48, 0x0F, 0x7E, 0xC0});
        a.btrImm(RAX, 63, true);
        a.code.insert(a.code.end(), {0x66, 0x48, 0x0F, 0x6E, 0xC0});
    } else if (symbol == "$F64.Sqrt") {
        a.code.insert(a.code.end(), {0xF2, 0x0F, 0x51, 0xC0});
    } else {
        return false;
    }
    a.ret();
    return true;
}

}
