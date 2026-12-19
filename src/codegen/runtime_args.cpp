#include "codegen/runtime.h"

namespace nife {
namespace {

using enum x64::Reg;

void emitWindowsArgs(x64::Assembler& a) {
    constexpr int argc = -8, argv = -16, result = -24, offset = -32, text = -40, remaining = -48;
    const auto loop = a.newLabel();
    const auto release = a.newLabel();
    const auto fail = a.newLabel();
    enterFrame(a, 112);
    a.callIat("GetCommandLineW");
    a.movStore(RAX, RBP, text, true);
    a.movRr(RCX, RAX, true);
    a.lea(RDX, RBP, argc);
    a.callIat("shell32.dll!CommandLineToArgvW");
    a.testRr(RAX, true);
    a.jzLabel(fail);
    a.movStore(RAX, RBP, argv, true);

    a.movLoad(RCX, RBP, text, true);
    a.callIat("lstrlenW");
    a.movRi(RCX, 3, false);
    a.imulRr(RAX, RCX, false);
    a.movLoad(RDX, RBP, argc, false);
    a.addRr(RAX, RDX, false);
    a.movStore(RAX, RBP, remaining, false);
    a.movRi(RCX, 8, false);
    a.imulRr(RCX, RDX, false);
    a.movStore(RCX, RBP, offset, true);
    a.addRr(RCX, RAX, false);
    a.lea(RCX, RCX, 8);
    a.callSymbol("$Buffer.New");
    a.movStore(RAX, RBP, result, true);
    a.movLoad(RDX, RBP, argc, false);
    a.movStore(RDX, RAX, 0, true);
    a.movLoad(RCX, RBP, offset, true);
    a.addRr(RAX, RCX, true);
    a.lea(RAX, RAX, 8);
    a.movStore(RAX, RBP, text, true);

    a.bind(loop);
    a.movLoad(RDX, RBP, offset, true);
    a.lea(RDX, RDX, -8);
    a.testRr(RDX, true);
    a.jzLabel(release);
    a.movStore(RDX, RBP, offset, true);
    a.movLoad(R8, RBP, argv, true);
    a.addRr(R8, RDX, true);
    a.movLoad(R8, R8, 0, true);
    a.movLoad(RAX, RBP, text, true);
    a.movLoad(R10, RBP, result, true);
    a.addRr(R10, RDX, true);
    a.movStore(RAX, R10, 8, true);
    a.movRi(RCX, 65001, false);
    a.xorRr(RDX, RDX, false);
    a.movRi(R9, 0xffffffffu, false);
    a.movStore(RAX, RSP, 32, true);
    a.movLoad(RAX, RBP, remaining, false);
    a.testRr(RAX, false);
    a.jzLabel(fail);
    a.movStore(RAX, RSP, 40, true);
    a.movStore(RDX, RSP, 48, true);
    a.movStore(RDX, RSP, 56, true);
    a.callIat("WideCharToMultiByte");
    a.testRr(RAX, false);
    a.jzLabel(fail);
    a.movsxd(RAX, RAX);
    a.movLoad(RDX, RBP, remaining, false);
    a.subRr(RDX, RAX, false);
    a.movStore(RDX, RBP, remaining, false);
    a.movLoad(RDX, RBP, text, true);
    a.addRr(RDX, RAX, true);
    a.movStore(RDX, RBP, text, true);
    a.jmpLabel(loop);

    a.bind(release);
    a.movLoad(RCX, RBP, argv, true);
    a.callIat("LocalFree");
    a.movLoad(RAX, RBP, result, true);
    leaveFrame(a);
    a.bind(fail);
    a.movRi(RCX, 1, false);
    a.callIat("ExitProcess");
    a.ud2();
}

}

bool emitArgs(x64::Assembler& a, Target target, std::string_view symbol) {
    if (symbol == "$Args.Init" && target == Target::WindowsX64) {
        emitWindowsArgs(a);
        return true;
    }
    const bool isCount = symbol == "$Args.Count";
    if (!isCount && symbol != "$Args.Get") return false;
    const auto empty = a.newLabel();
    a.xorRr(RAX, RAX, false);
    a.leaData(R10, kArgsDataOffset);
    a.movLoad(R10, R10, 0, true);
    a.testRr(R10, true);
    a.jzLabel(empty);
    a.movLoad(RAX, R10, 0, false);
    a.testRr(RAX, false);
    a.jzLabel(empty);
    a.lea(RAX, RAX, -1);
    if (isCount) {
        a.bind(empty);
    } else {
        a.movRr(RDX, argReg(target, 0), false);
        a.cmpRr(RDX, RAX, false);
        a.jccLabel(x64::Cond::AE, empty);
        a.movRi(RAX, 8, false);
        a.imulRr(RAX, RDX, true);
        a.addRr(RAX, R10, true);
        a.movLoad(RAX, RAX, 16, true);
        a.ret();
        a.bind(empty);
        a.leaString(RAX, "");
    }
    a.ret();
    return true;
}

}
