#include "codegen/runtime.h"

namespace nife {
namespace {

using enum x64::Reg;
using x64::Cond;

void fail(x64::Assembler& a, Target target, const char* message) {
    const auto arg = argReg(target, 0);
    a.leaString(arg, message);
    a.callSymbol("$Console.Error");
    a.movRi(arg, 101, false);
    if (target == Target::WindowsX64) {
        a.callIat("ExitProcess");
    } else {
        a.movRi(RAX, 231, false);
        a.syscall();
    }
    a.ud2();
}

void allocate(x64::Assembler& a, Target target) {
    const auto invalid = a.newLabel();
    const auto failed = a.newLabel();
    const bool windows = target == Target::WindowsX64;
    enterFrame(a, windows ? 48 : 16);
    a.movsxd(RAX, argReg(target, 0));
    a.testRr(RAX, true);
    a.jccLabel(Cond::L, invalid);
    a.movStore(RAX, RBP, -8, true);
    a.lea(argReg(target, 1), RAX, 8);
    if (windows) {
        a.movRi(RCX, 0, false);
        a.movRi(R8, 0x3000, false);
        a.movRi(R9, 4, false);
        a.callIat("VirtualAlloc");
        a.testRr(RAX, true);
        a.jzLabel(failed);
    } else {
        a.movRi(RAX, 9, false);
        a.movRi(RDI, 0, false);
        a.movRi(RDX, 3, false);
        a.movRi(R10, 0x22, false);
        a.movRi(R8, 0xffffffff, false);
        a.movRi(R9, 0, false);
        a.syscall();
        a.testRr(RAX, true);
        a.jccLabel(Cond::L, failed);
    }
    a.movLoad(R10, RBP, -8, true);
    a.movStore(R10, RAX, 0, true);
    a.lea(RAX, RAX, 8);
    leaveFrame(a);
    a.bind(invalid);
    fail(a, target, "negative buffer length\n");
    a.bind(failed);
    fail(a, target, "buffer allocation failed\n");
}

void release(x64::Assembler& a, Target target) {
    const auto done = a.newLabel();
    const auto ptr = argReg(target, 0);
    a.testRr(ptr, true);
    a.jzLabel(done);
    a.lea(ptr, ptr, -8);
    if (target == Target::WindowsX64) {
        enterFrame(a, 32);
        a.movRi(RDX, 0, false);
        a.movRi(R8, 0x8000, false);
        a.callIat("VirtualFree");
        leaveFrame(a);
    } else {
        a.movLoad(RSI, RDI, 0, true);
        a.lea(RSI, RSI, 8);
        a.movRi(RAX, 11, false);
        a.syscall();
    }
    a.bind(done);
    a.ret();
}

void accessBuffer(x64::Assembler& a, Target target, bool write, bool word) {
    const auto ptr = argReg(target, 0);
    const auto value = argReg(target, 2);
    const auto invalid = a.newLabel();
    a.movRr(RAX, argReg(target, 1), false);
    a.lea(R10, RAX, word ? 4 : 1);
    a.movLoad(R11, ptr, -8, true);
    a.cmpRr(R10, R11, true);
    a.jccLabel(Cond::A, invalid);
    a.addRr(RAX, ptr, true);
    if (write) {
        if (word) a.movStore(value, RAX, 0, false);
        else a.movStore8(value, RAX, 0);
    } else {
        if (word) a.movLoad(RAX, RAX, 0, false);
        else a.movLoad8(RAX, RAX, 0);
    }
    a.ret();
    a.bind(invalid);
    enterFrame(a, 32);
    fail(a, target, "buffer index out of bounds\n");
}

void scanString(x64::Assembler& a, Target target, bool byteAt) {
    const auto ptr = argReg(target, 0);
    const auto end = a.newLabel();
    if (byteAt) {
        const auto loop = a.newLabel();
        a.testRr(argReg(target, 1), false);
        a.jccLabel(Cond::L, end);
        a.movRi(RAX, 0, false);
        a.bind(loop);
        a.movLoad8(R10, ptr, 0);
        a.testRr(R10, false);
        a.jzLabel(end);
        const auto next = a.newLabel();
        a.cmpRr(RAX, argReg(target, 1), false);
        a.jccLabel(Cond::NE, next);
        a.movRr(RAX, R10, false);
        a.ret();
        a.bind(next);
        a.lea(ptr, ptr, 1);
        a.lea(RAX, RAX, 1);
        a.jmpLabel(loop);
        a.bind(end);
        enterFrame(a, 32);
        fail(a, target, "string index out of bounds\n");
        return;
    }
    const auto alignLoop = a.newLabel();
    const auto wordLoop = a.newLabel();
    const auto found = a.newLabel();
    const auto tailLoop = a.newLabel();
    const auto finish = a.newLabel();
    a.movRr(R9, ptr, true);
    a.movRr(R10, ptr, true);
    a.andImm(R10, 7, true);
    a.testRr(R10, true);
    a.jzLabel(wordLoop);
    a.bind(alignLoop);
    a.movLoad8(R10, ptr, 0);
    a.testRr(R10, false);
    a.jzLabel(finish);
    a.lea(ptr, ptr, 1);
    a.movRr(R10, ptr, true);
    a.andImm(R10, 7, true);
    a.testRr(R10, true);
    a.jnzLabel(alignLoop);
    a.bind(wordLoop);
    a.movRi(R11, 0x0101010101010101ULL, true);
    a.movRi(RDX, 0x8080808080808080ULL, true);
    a.bind(found);
    a.movLoad(R10, ptr, 0, true);
    a.movRr(R8, R10, true);
    a.subRr(R8, R11, true);
    a.notR(R10, true);
    a.andRr(R10, RDX, true);
    a.andRr(R8, R10, true);
    a.testRr(R8, true);
    a.jnzLabel(tailLoop);
    a.lea(ptr, ptr, 8);
    a.jmpLabel(found);
    a.bind(tailLoop);
    a.movLoad8(R10, ptr, 0);
    a.testRr(R10, false);
    a.jzLabel(finish);
    a.lea(ptr, ptr, 1);
    a.jmpLabel(tailLoop);
    a.bind(finish);
    a.movRr(RAX, ptr, true);
    a.subRr(RAX, R9, true);
    a.ret();
}

void stringToBuffer(x64::Assembler& a, Target target) {
    const auto arg = argReg(target, 0);
    const auto invalid = a.newLabel();
    const auto loop = a.newLabel();
    const auto done = a.newLabel();
    enterFrame(a, target == Target::WindowsX64 ? 48 : 16);
    a.movStore(arg, RBP, -8, true);
    a.callSymbol("$Str.Length");
    a.movRi(R10, 0x7fffffff, false);
    a.cmpRr(RAX, R10, true);
    a.jccLabel(Cond::A, invalid);
    a.movRr(arg, RAX, false);
    a.callSymbol("$Buffer.New");
    a.movLoad(RCX, RAX, -8, true);
    a.testRr(RCX, true);
    a.jzLabel(done);
    a.movLoad(R10, RBP, -8, true);
    a.movRr(R11, RAX, true);
    a.bind(loop);
    a.movLoad8(RDX, R10, 0);
    a.movStore8(RDX, R11, 0);
    a.lea(R10, R10, 1);
    a.lea(R11, R11, 1);
    a.lea(RCX, RCX, -1);
    a.testRr(RCX, true);
    a.jnzLabel(loop);
    a.bind(done);
    leaveFrame(a);
    a.bind(invalid);
    fail(a, target, "string too long for buffer\n");
}

void compareStrings(x64::Assembler& a, Target target, bool equal) {
    const auto left = argReg(target, 0);
    const auto right = argReg(target, 1);
    const auto loop = a.newLabel();
    const auto done = a.newLabel();
    a.bind(loop);
    a.movLoad8(RAX, left, 0);
    a.movLoad8(R10, right, 0);
    a.cmpRr(RAX, R10, false);
    a.jccLabel(Cond::NE, done);
    a.lea(left, left, 1);
    a.lea(right, right, 1);
    a.testRr(RAX, false);
    a.jnzLabel(loop);
    a.bind(done);
    a.setccAl(equal ? Cond::E : Cond::NE);
    a.ret();
}

}

void boundsFail(x64::Assembler& a, Target target) {
    enterFrame(a, 32);
    fail(a, target, "buffer index out of bounds\n");
}

bool emitMemory(x64::Assembler& a, Target target, std::string_view symbol) {
    if (symbol == "$Buffer.BoundsFail") {
        boundsFail(a, target);
    } else if (symbol == "$Buffer.New") {
        allocate(a, target);
    } else if (symbol == "$Buffer.Drop") {
        release(a, target);
    } else if (symbol == "$Buffer.Length") {
        a.movLoad(RAX, argReg(target, 0), -8, false);
        a.ret();
    } else if (symbol == "$Buffer.ReadByte" || symbol == "$Buffer.WriteByte" ||
               symbol == "$Buffer.Read32" || symbol == "$Buffer.Write32") {
        accessBuffer(a, target, symbol.starts_with("$Buffer.Write"), symbol.ends_with("32"));
    } else if (symbol == "$Buffer.Pointer") {
        a.movRr(RAX, argReg(target, 0), true);
        a.ret();
    } else if (symbol == "$Str.Length" || symbol == "$Str.ByteAt") {
        scanString(a, target, symbol == "$Str.ByteAt");
    } else if (symbol == "$Str.ToBuffer") {
        stringToBuffer(a, target);
    } else if (symbol == "$Str.Equal" || symbol == "$Str.NotEqual") {
        compareStrings(a, target, symbol == "$Str.Equal");
    } else {
        return false;
    }
    return true;
}

}
