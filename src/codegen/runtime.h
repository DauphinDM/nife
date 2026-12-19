#pragma once

#include "codegen/target.h"
#include "codegen/x64.h"

#include <cstdint>
#include <string_view>

namespace nife {

inline constexpr std::uint32_t kArgsDataOffset = 48;

inline x64::Reg argReg(Target target, unsigned index) {
    using enum x64::Reg;
    constexpr x64::Reg sysv[] = {RDI, RSI, RDX, RCX, R8, R9};
    constexpr x64::Reg win64[] = {RCX, RDX, R8, R9};
    return target == Target::WindowsX64 ? win64[index] : sysv[index];
}

inline void enterFrame(x64::Assembler& a, std::uint32_t bytes) {
    a.pushRbp();
    a.movRbpRsp();
    if (bytes != 0) a.subRspImm32((bytes + 15u) & ~15u);
}

inline void leaveFrame(x64::Assembler& a) {
    a.movRspRbp();
    a.popRbp();
    a.ret();
}

bool emitIo(x64::Assembler& a, Target target, std::string_view symbol);
bool emitArgs(x64::Assembler& a, Target target, std::string_view symbol);
bool emitMemory(x64::Assembler& a, Target target, std::string_view symbol, bool shared);
bool emitMath(x64::Assembler& a, Target target, std::string_view symbol);

}
