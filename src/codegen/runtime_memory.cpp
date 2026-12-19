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

void lockList(x64::Assembler& a, x64::Reg base, x64::Reg scratch) {
    const auto spin = a.newLabel();
    a.movRi(scratch, 1, false);
    a.bind(spin);
    a.xchgStore(scratch, base, 8, false);
    a.testRr(scratch, false);
    a.jnzLabel(spin);
}

void unlockList(x64::Assembler& a, x64::Reg base, x64::Reg scratch) {
    a.xorRr(scratch, scratch, false);
    a.movStore(scratch, base, 8, false);
}

void allocate(x64::Assembler& a, Target target, bool shared) {
    const auto invalid = a.newLabel();
    const auto failed = a.newLabel();
    const auto scan = a.newLabel();
    const auto next = a.newLabel();
    const auto fresh = a.newLabel();
    const auto zeroChunks = a.newLabel();
    const auto zeroTail = a.newLabel();
    const auto cachedDone = a.newLabel();
    const auto returned = a.newLabel();
    const bool windows = target == Target::WindowsX64;
    enterFrame(a, windows ? 64 : 32);
    a.movsxd(RAX, argReg(target, 0));
    a.testRr(RAX, true);
    a.jccLabel(Cond::L, invalid);
    a.movStore(RAX, RBP, -8, true);
    a.leaData(R10, 0);
    if (shared) lockList(a, R10, R9);
    a.movLoad(R11, R10, 0, true);
    a.bind(scan);
    a.testRr(R11, true);
    a.jzLabel(fresh);
    a.movLoad(R8, R11, -16, true);
    a.movLoad(RAX, RBP, -8, true);
    a.cmpRr(R8, RAX, true);
    a.jccLabel(Cond::B, next);
    a.movLoad(R9, R11, 0, true);
    a.movStore(R9, R10, 0, true);
    a.movStore(RAX, R11, -8, true);
    a.movRr(RCX, RAX, true);
    a.movRr(R9, R11, true);
    a.movRi(RDX, 0, false);
    a.bind(zeroChunks);
    a.cmpImm(RCX, 8, true);
    a.jccLabel(Cond::B, zeroTail);
    a.movStore(RDX, R9, 0, true);
    a.lea(R9, R9, 8);
    a.subImm(RCX, 8, true);
    a.jmpLabel(zeroChunks);
    a.bind(zeroTail);
    a.testRr(RCX, true);
    a.jzLabel(cachedDone);
    a.movStore8(RDX, R9, 0);
    a.lea(R9, R9, 1);
    a.subImm(RCX, 1, true);
    a.jmpLabel(zeroTail);
    a.bind(cachedDone);
    a.movRr(RAX, R11, true);
    if (shared) {
        a.leaData(R10, 0);
        unlockList(a, R10, R9);
    }
    a.jmpLabel(returned);
    a.bind(next);
    a.movRr(R10, R11, true);
    a.movLoad(R11, R11, 0, true);
    a.jmpLabel(scan);

    a.bind(fresh);
    a.movLoad(R8, RBP, -8, true);
    a.addImm(R8, 4111, true);
    a.andImm(R8, -4096, true);
    a.movStore(R8, RBP, -16, true);
    if (windows) {
        a.movRr(RDX, R8, true);
        a.movRi(RCX, 0, false);
        a.movRi(R8, 0x3000, false);
        a.movRi(R9, 4, false);
        a.callIat("VirtualAlloc");
        a.testRr(RAX, true);
        a.jzLabel(failed);
    } else {
        a.movRr(RSI, R8, true);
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
    a.movLoad(R10, RBP, -16, true);
    a.subImm(R10, 16, true);
    a.movStore(R10, RAX, 0, true);
    a.movLoad(R11, RBP, -8, true);
    a.movStore(R11, RAX, 8, true);
    a.lea(RAX, RAX, 16);
    if (shared) {
        a.leaData(R10, 0);
        unlockList(a, R10, R9);
    }
    a.bind(returned);
    leaveFrame(a);
    a.bind(invalid);
    fail(a, target, "negative buffer length\n");
    a.bind(failed);
    fail(a, target, "buffer allocation failed\n");
}

void release(x64::Assembler& a, Target target, bool shared) {
    const auto done = a.newLabel();
    const auto destroy = a.newLabel();
    const auto ptr = argReg(target, 0);
    a.testRr(ptr, true);
    a.jzLabel(done);
    a.movLoad(R11, ptr, -16, true);
    a.cmpImm(R11, 65536, true);
    a.jccLabel(Cond::A, destroy);
    a.leaData(R10, 0);
    if (shared) lockList(a, R10, R9);
    a.movLoad(R8, R10, 0, true);
    a.movStore(R8, ptr, 0, true);
    a.movStore(ptr, R10, 0, true);
    if (shared) unlockList(a, R10, R9);
    a.jmpLabel(done);
    a.bind(destroy);
    if (target == Target::WindowsX64) {
        a.lea(ptr, ptr, -16);
        enterFrame(a, 32);
        a.movRi(RDX, 0, false);
        a.movRi(R8, 0x8000, false);
        a.callIat("VirtualFree");
        leaveFrame(a);
    } else {
        a.lea(ptr, ptr, -16);
        a.lea(RSI, R11, 16);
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
    const auto nextBlock = a.newLabel();
    const auto blockLoop = a.newLabel();
    a.movRr(R9, ptr, true);
    a.movRr(R10, ptr, true);
    a.andImm(R10, -16, true);
    a.movRr(R8, ptr, true);
    a.andImm(R8, 15, false);
    a.pxorXmm(1, 1);
    a.movdqaXmmLoad(0, R10);
    a.pcmpeqbXmm(0, 1);
    a.pmovmskb(RAX, 0);
    a.movRr(RCX, R8, false);
    a.shiftCl(x64::ShiftOp::Shr, RAX, false);
    a.testRr(RAX, false);
    a.jzLabel(nextBlock);
    a.bsfRr(RAX, RAX);
    a.ret();
    a.bind(nextBlock);
    a.lea(R10, R10, 16);
    a.bind(blockLoop);
    a.movdqaXmmLoad(0, R10);
    a.pcmpeqbXmm(0, 1);
    a.pmovmskb(RAX, 0);
    a.testRr(RAX, false);
    a.jzLabel(nextBlock);
    a.bsfRr(RAX, RAX);
    a.addRr(R10, RAX, true);
    a.movRr(RAX, R10, true);
    a.subRr(RAX, R9, true);
    a.ret();
}

void stringToBuffer(x64::Assembler& a, Target target) {
    const auto arg = argReg(target, 0);
    const auto invalid = a.newLabel();
    const auto wideLoop = a.newLabel();
    const auto wordLoop = a.newLabel();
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
    a.bind(wideLoop);
    a.cmpImm(RCX, 16, true);
    a.jccLabel(Cond::B, wordLoop);
    a.movdquXmmLoad(0, R10);
    a.movdquXmmStore(0, R11);
    a.lea(R10, R10, 16);
    a.lea(R11, R11, 16);
    a.subImm(RCX, 16, true);
    a.jmpLabel(wideLoop);
    a.bind(wordLoop);
    a.cmpImm(RCX, 8, true);
    a.jccLabel(Cond::B, loop);
    a.movLoad(R8, R10, 0, true);
    a.movStore(R8, R11, 0, true);
    a.lea(R10, R10, 8);
    a.lea(R11, R11, 8);
    a.subImm(RCX, 8, true);
    a.jmpLabel(wordLoop);
    a.bind(loop);
    a.testRr(RCX, true);
    a.jzLabel(done);
    a.movLoad8(RDX, R10, 0);
    a.movStore8(RDX, R11, 0);
    a.lea(R10, R10, 1);
    a.lea(R11, R11, 1);
    a.lea(RCX, RCX, -1);
    a.jmpLabel(loop);
    a.bind(done);
    leaveFrame(a);
    a.bind(invalid);
    fail(a, target, "string too long for buffer\n");
}

void startsWith(x64::Assembler& a, Target target) {
    const auto arg0 = argReg(target, 0);
    const auto arg1 = argReg(target, 1);
    const auto loop = a.newLabel();
    const auto yes = a.newLabel();
    const auto no = a.newLabel();
    a.movRr(R10, arg0, true);
    a.movRr(R11, arg1, true);
    a.bind(loop);
    a.movLoad8(RAX, R11, 0);
    a.testRr(RAX, false);
    a.jzLabel(yes);
    a.cmpAlMem(R10, 0);
    a.jccShortLabel(Cond::NE, no);
    a.incR(R10, true);
    a.incR(R11, true);
    a.jmpShortLabel(loop);
    a.bind(yes);
    a.movRi(RAX, 1, false);
    a.ret();
    a.bind(no);
    a.xorRr(RAX, RAX, false);
    a.ret();
}

void endsWith(x64::Assembler& a, Target target) {
    const auto arg0 = argReg(target, 0);
    const auto arg1 = argReg(target, 1);
    const auto loop = a.newLabel();
    const auto yes = a.newLabel();
    const auto no = a.newLabel();
    const auto done = a.newLabel();
    enterFrame(a, target == Target::WindowsX64 ? 64 : 32);
    a.movStore(arg0, RBP, -8, true);
    a.movStore(arg1, RBP, -16, true);
    a.movRr(arg0, arg1, true);
    a.callSymbol("$Str.Length");
    a.movStore(RAX, RBP, -24, true);
    a.movLoad(arg0, RBP, -8, true);
    a.callSymbol("$Str.Length");
    a.movLoad(R10, RBP, -24, true);
    a.cmpRr(R10, RAX, true);
    a.jccLabel(Cond::A, no);
    a.movRr(R11, RAX, true);
    a.subRr(R11, R10, true);
    a.movLoad(RCX, RBP, -8, true);
    a.addRr(RCX, R11, true);
    a.movLoad(RDX, RBP, -16, true);
    a.bind(loop);
    a.movLoad8(RAX, RDX, 0);
    a.testRr(RAX, false);
    a.jzLabel(yes);
    a.cmpAlMem(RCX, 0);
    a.jccLabel(Cond::NE, no);
    a.incR(RCX, true);
    a.incR(RDX, true);
    a.jmpShortLabel(loop);
    a.bind(yes);
    a.movRi(RAX, 1, false);
    a.jmpShortLabel(done);
    a.bind(no);
    a.xorRr(RAX, RAX, false);
    a.bind(done);
    leaveFrame(a);
}

void bufferCompare(x64::Assembler& a, Target target) {
    const auto arg0 = argReg(target, 0);
    const auto arg1 = argReg(target, 1);
    const auto wideLoop = a.newLabel();
    const auto wordLoop = a.newLabel();
    const auto byteLoop = a.newLabel();
    const auto doneTail = a.newLabel();
    const auto zero = a.newLabel();
    const auto less = a.newLabel();
    const auto greater = a.newLabel();
    a.movRr(R10, arg0, true);
    a.movRr(R11, arg1, true);
    a.movLoad(R8, R10, -8, true);
    a.movLoad(R9, R11, -8, true);
    a.bind(wideLoop);
    a.cmpImm(R8, 16, true);
    a.jccLabel(Cond::B, wordLoop);
    a.cmpImm(R9, 16, true);
    a.jccLabel(Cond::B, wordLoop);
    a.movdquXmmLoad(0, R10);
    a.movdquXmmLoad(1, R11);
    a.pcmpeqbXmm(0, 1);
    a.pmovmskb(RAX, 0);
    a.cmpImm(RAX, 0xFFFF, false);
    a.jccLabel(Cond::NE, byteLoop);
    a.lea(R10, R10, 16);
    a.lea(R11, R11, 16);
    a.subImm(R8, 16, true);
    a.subImm(R9, 16, true);
    a.jmpLabel(wideLoop);
    a.bind(wordLoop);
    a.cmpImm(R8, 8, true);
    a.jccLabel(Cond::B, byteLoop);
    a.cmpImm(R9, 8, true);
    a.jccLabel(Cond::B, byteLoop);
    a.movLoad(RAX, R10, 0, true);
    a.cmpRrMem(RAX, R11, 0, true);
    a.jccShortLabel(Cond::NE, byteLoop);
    a.lea(R10, R10, 8);
    a.lea(R11, R11, 8);
    a.subImm(R8, 8, true);
    a.subImm(R9, 8, true);
    a.jmpShortLabel(wordLoop);
    a.bind(byteLoop);
    a.testRr(R8, true);
    a.jzLabel(doneTail);
    a.testRr(R9, true);
    a.jzLabel(doneTail);
    a.movLoad8(RAX, R10, 0);
    a.movLoad8(RDX, R11, 0);
    a.cmpRr(RAX, RDX, false);
    a.jccShortLabel(Cond::B, less);
    a.jccShortLabel(Cond::A, greater);
    a.incR(R10, true);
    a.incR(R11, true);
    a.subImm(R8, 1, true);
    a.subImm(R9, 1, true);
    a.jmpShortLabel(byteLoop);
    a.bind(doneTail);
    a.cmpRr(R8, R9, true);
    a.jccShortLabel(Cond::E, zero);
    a.jccShortLabel(Cond::B, less);
    a.bind(greater);
    a.movRi(RAX, 1, false);
    a.ret();
    a.bind(less);
    a.movRi(RAX, 0xFFFFFFFFULL, false);
    a.ret();
    a.bind(zero);
    a.xorRr(RAX, RAX, false);
    a.ret();
}

void bufferCopy(x64::Assembler& a, Target target) {
    const auto arg0 = argReg(target, 0);
    const auto arg1 = argReg(target, 1);
    const auto arg2 = argReg(target, 2);
    const auto arg3 = argReg(target, 3);
    const auto wideLoop = a.newLabel();
    const auto wordLoop = a.newLabel();
    const auto byteLoop = a.newLabel();
    const auto success = a.newLabel();
    const auto invalid = a.newLabel();
    a.movRr(R10, arg0, true);
    a.movRr(R11, arg2, true);
    if (target == Target::WindowsX64) a.movLoad(RAX, RSP, 40, true);
    else a.movRr(RAX, argReg(target, 4), true);
    a.movsxd(RAX, RAX);
    a.movsxd(R8, arg1);
    a.movsxd(R9, arg3);
    a.testRr(R8, true);
    a.jccLabel(Cond::L, invalid);
    a.testRr(R9, true);
    a.jccLabel(Cond::L, invalid);
    a.testRr(RAX, true);
    a.jccLabel(Cond::L, invalid);
    a.movLoad(RCX, R10, -8, true);
    a.movLoad(RDX, R11, -8, true);
    a.subRr(RCX, RAX, true);
    a.cmpRr(R8, RCX, true);
    a.jccLabel(Cond::G, invalid);
    a.subRr(RDX, RAX, true);
    a.cmpRr(R9, RDX, true);
    a.jccLabel(Cond::G, invalid);
    a.testRr(RAX, true);
    a.jzLabel(success);
    a.addRr(R10, R8, true);
    a.addRr(R11, R9, true);
    a.bind(wideLoop);
    a.cmpImm(RAX, 16, true);
    a.jccLabel(Cond::B, wordLoop);
    a.movdquXmmLoad(0, R10);
    a.movdquXmmStore(0, R11);
    a.lea(R10, R10, 16);
    a.lea(R11, R11, 16);
    a.subImm(RAX, 16, true);
    a.jmpLabel(wideLoop);
    a.bind(wordLoop);
    a.cmpImm(RAX, 8, true);
    a.jccLabel(Cond::B, byteLoop);
    a.movLoad(RCX, R10, 0, true);
    a.movStore(RCX, R11, 0, true);
    a.lea(R10, R10, 8);
    a.lea(R11, R11, 8);
    a.subImm(RAX, 8, true);
    a.jmpLabel(wordLoop);
    a.bind(byteLoop);
    a.testRr(RAX, true);
    a.jzLabel(success);
    a.movLoad8(RCX, R10, 0);
    a.movStore8(RCX, R11, 0);
    a.incR(R10, true);
    a.incR(R11, true);
    a.subImm(RAX, 1, true);
    a.jnzLabel(byteLoop);
    a.bind(success);
    a.movRi(RAX, 1, false);
    a.ret();
    a.bind(invalid);
    a.xorRr(RAX, RAX, false);
    a.ret();
}

void bufferMove(x64::Assembler& a, Target target) {
    const auto arg0 = argReg(target, 0);
    const auto arg1 = argReg(target, 1);
    const auto arg2 = argReg(target, 2);
    const auto arg3 = argReg(target, 3);
    const auto forwardWide = a.newLabel();
    const auto forwardWord = a.newLabel();
    const auto forwardByte = a.newLabel();
    const auto backward = a.newLabel();
    const auto backwardWide = a.newLabel();
    const auto backwardWord = a.newLabel();
    const auto backwardByte = a.newLabel();
    const auto backwardLoop = a.newLabel();
    const auto success = a.newLabel();
    const auto invalid = a.newLabel();
    a.movRr(R10, arg0, true);
    a.movRr(R11, R10, true);
    a.movsxd(RAX, arg3);
    a.movsxd(R9, arg2);
    a.movsxd(R8, arg1);
    a.testRr(R8, true);
    a.jccLabel(Cond::L, invalid);
    a.testRr(R9, true);
    a.jccLabel(Cond::L, invalid);
    a.testRr(RAX, true);
    a.jccLabel(Cond::L, invalid);
    a.movLoad(RCX, R10, -8, true);
    a.subRr(RCX, RAX, true);
    a.cmpRr(R8, RCX, true);
    a.jccLabel(Cond::G, invalid);
    a.cmpRr(R9, RCX, true);
    a.jccLabel(Cond::G, invalid);
    a.testRr(RAX, true);
    a.jzLabel(success);
    a.cmpRr(R9, R8, true);
    a.jccLabel(Cond::E, success);
    a.jccLabel(Cond::G, backward);
    a.addRr(R10, R8, true);
    a.addRr(R11, R9, true);
    a.bind(forwardWide);
    a.cmpImm(RAX, 16, true);
    a.jccLabel(Cond::B, forwardWord);
    a.movdquXmmLoad(0, R10);
    a.movdquXmmStore(0, R11);
    a.lea(R10, R10, 16);
    a.lea(R11, R11, 16);
    a.subImm(RAX, 16, true);
    a.jmpLabel(forwardWide);
    a.bind(forwardWord);
    a.cmpImm(RAX, 8, true);
    a.jccLabel(Cond::B, forwardByte);
    a.movLoad(RCX, R10, 0, true);
    a.movStore(RCX, R11, 0, true);
    a.lea(R10, R10, 8);
    a.lea(R11, R11, 8);
    a.subImm(RAX, 8, true);
    a.jmpLabel(forwardWord);
    a.bind(forwardByte);
    a.testRr(RAX, true);
    a.jzLabel(success);
    a.movLoad8(RCX, R10, 0);
    a.movStore8(RCX, R11, 0);
    a.incR(R10, true);
    a.incR(R11, true);
    a.subImm(RAX, 1, true);
    a.jnzLabel(forwardByte);
    a.jmpLabel(success);
    a.bind(backward);
    a.addRr(R10, R8, true);
    a.addRr(R10, RAX, true);
    a.addRr(R11, R9, true);
    a.addRr(R11, RAX, true);
    a.bind(backwardWide);
    a.cmpImm(RAX, 16, true);
    a.jccLabel(Cond::B, backwardWord);
    a.subImm(R10, 16, true);
    a.subImm(R11, 16, true);
    a.movdquXmmLoad(0, R10);
    a.movdquXmmStore(0, R11);
    a.subImm(RAX, 16, true);
    a.jmpLabel(backwardWide);
    a.bind(backwardWord);
    a.cmpImm(RAX, 8, true);
    a.jccLabel(Cond::B, backwardByte);
    a.subImm(R10, 8, true);
    a.subImm(R11, 8, true);
    a.movLoad(RCX, R10, 0, true);
    a.movStore(RCX, R11, 0, true);
    a.subImm(RAX, 8, true);
    a.jmpLabel(backwardWord);
    a.bind(backwardByte);
    a.testRr(RAX, true);
    a.jzLabel(success);
    a.bind(backwardLoop);
    a.subImm(R10, 1, true);
    a.subImm(R11, 1, true);
    a.movLoad8(RCX, R10, 0);
    a.movStore8(RCX, R11, 0);
    a.subImm(RAX, 1, true);
    a.jnzLabel(backwardLoop);
    a.bind(success);
    a.movRi(RAX, 1, false);
    a.ret();
    a.bind(invalid);
    a.xorRr(RAX, RAX, false);
    a.ret();
}

void equalIgnoreCase(x64::Assembler& a, Target target) {
    const auto arg0 = argReg(target, 0);
    const auto arg1 = argReg(target, 1);
    const auto left = R10;
    const auto right = R11;
    const auto wordLoop = a.newLabel();
    const auto byteLoop = a.newLabel();
    const auto advance = a.newLabel();
    const auto doneFoldA = a.newLabel();
    const auto doneFoldB = a.newLabel();
    const auto done = a.newLabel();
    a.movRr(left, arg0, true);
    a.movRr(right, arg1, true);
    a.movRi(RAX, 0x40404040ULL, false);
    a.movdXmm(RAX, 4);
    a.pshufdXmm(4, 4, 0);
    a.movRi(RAX, 0x5B5B5B5BULL, false);
    a.movdXmm(RAX, 5);
    a.pshufdXmm(5, 5, 0);
    a.movRi(R8, 0x20202020ULL, false);
    a.bind(wordLoop);
    a.movRr(RAX, left, false);
    a.andEaxImm32(4095);
    a.cmpEaxImm32(4080);
    a.jccLabel(Cond::A, byteLoop);
    a.movRr(RAX, right, false);
    a.andEaxImm32(4095);
    a.cmpEaxImm32(4080);
    a.jccLabel(Cond::A, byteLoop);
    a.movdquXmmLoad(0, left);
    a.movdquXmmLoad(1, right);
    a.movdqaXmm(2, 0);
    a.pcmpgtbXmm(2, 4);
    a.movdqaXmm(3, 5);
    a.pcmpgtbXmm(3, 0);
    a.pandXmm(2, 3);
    a.movdXmm(R8, 3);
    a.pshufdXmm(3, 3, 0);
    a.pandXmm(2, 3);
    a.paddbXmm(0, 2);
    a.movdqaXmm(2, 1);
    a.pcmpgtbXmm(2, 4);
    a.movdqaXmm(3, 5);
    a.pcmpgtbXmm(3, 1);
    a.pandXmm(2, 3);
    a.movdXmm(R8, 3);
    a.pshufdXmm(3, 3, 0);
    a.pandXmm(2, 3);
    a.paddbXmm(1, 2);
    a.pxorXmm(2, 2);
    a.movdqaXmm(3, 0);
    a.pcmpeqbXmm(3, 2);
    a.pmovmskb(RDX, 3);
    a.pcmpeqbXmm(0, 1);
    a.pmovmskb(RAX, 0);
    a.cmpImm(RAX, 0xFFFF, false);
    a.jccLabel(Cond::NE, byteLoop);
    a.testRr(RDX, false);
    a.jzLabel(advance);
    a.xorRr(RAX, RAX, false);
    a.jmpLabel(done);
    a.bind(advance);
    a.lea(left, left, 16);
    a.lea(right, right, 16);
    a.jmpLabel(wordLoop);
    a.bind(byteLoop);
    a.movLoad8(RAX, left, 0);
    a.movLoad8(RDX, right, 0);
    a.cmpImm(RAX, 65, false);
    a.jccLabel(Cond::L, doneFoldA);
    a.cmpImm(RAX, 90, false);
    a.jccLabel(Cond::G, doneFoldA);
    a.addImm(RAX, 32, false);
    a.bind(doneFoldA);
    a.cmpImm(RDX, 65, false);
    a.jccLabel(Cond::L, doneFoldB);
    a.cmpImm(RDX, 90, false);
    a.jccLabel(Cond::G, doneFoldB);
    a.addImm(RDX, 32, false);
    a.bind(doneFoldB);
    a.cmpRr(RAX, RDX, false);
    a.jccShortLabel(Cond::NE, done);
    a.incR(left, true);
    a.incR(right, true);
    a.testRr(RAX, false);
    a.jnzLabel(byteLoop);
    a.bind(done);
    a.setccAl(Cond::E);
    a.ret();
}

void parseI64(x64::Assembler& a, Target target) {
    const auto arg0 = argReg(target, 0);
    const auto arg1 = argReg(target, 1);
    const auto loop = a.newLabel();
    const auto notMinus = a.newLabel();
    const auto signDone = a.newLabel();
    const auto boundOk = a.newLabel();
    const auto done = a.newLabel();
    const auto store = a.newLabel();
    const auto fail = a.newLabel();
    a.movRr(R10, arg0, true);
    a.movRr(R11, arg1, true);
    a.xorRr(R8, R8, false);
    a.movLoad8(RAX, R10, 0);
    a.testRr(RAX, false);
    a.jzLabel(fail);
    a.cmpImm(RAX, 45, false);
    a.jccLabel(Cond::NE, notMinus);
    a.movRi(R8, 1, false);
    a.incR(R10, true);
    a.jmpLabel(signDone);
    a.bind(notMinus);
    a.cmpImm(RAX, 43, false);
    a.jccLabel(Cond::NE, signDone);
    a.incR(R10, true);
    a.bind(signDone);
    a.movLoad8(RAX, R10, 0);
    a.testRr(RAX, false);
    a.jzLabel(fail);
    a.xorRr(R9, R9, true);
    a.movRi(RCX, static_cast<std::uint64_t>(-922337203685477580LL), true);
    a.bind(loop);
    a.movLoad8(RAX, R10, 0);
    a.testRr(RAX, false);
    a.jzLabel(done);
    a.subImm(RAX, 48, false);
    a.cmpImm(RAX, 9, false);
    a.jccLabel(Cond::A, fail);
    a.cmpRr(R9, RCX, true);
    a.jccLabel(Cond::L, fail);
    a.jccLabel(Cond::NE, boundOk);
    a.cmpImm(RAX, 8, false);
    a.jccLabel(Cond::G, fail);
    a.testRr(R8, false);
    a.jnzLabel(boundOk);
    a.cmpImm(RAX, 8, false);
    a.jccLabel(Cond::E, fail);
    a.bind(boundOk);
    a.imulImm(R9, R9, 10, true);
    a.subRr(R9, RAX, true);
    a.incR(R10, true);
    a.jmpLabel(loop);
    a.bind(done);
    a.testRr(R8, false);
    a.jnzLabel(store);
    a.negR(R9, true);
    a.bind(store);
    a.movStore(R9, R11, 0, true);
    a.movRi(RAX, 1, false);
    a.ret();
    a.bind(fail);
    a.xorRr(RAX, RAX, false);
    a.ret();
}

void findSearch(x64::Assembler& a) {
    const auto loop = a.newLabel();
    const auto tail = a.newLabel();
    const auto tailCompare = a.newLabel();
    const auto scalarCompare = a.newLabel();
    const auto nextTail = a.newLabel();
    const auto nextCandidate = a.newLabel();
    const auto advance = a.newLabel();
    const auto found = a.newLabel();
    const auto notFound = a.newLabel();
    a.movLoad8(RAX, R11, 0);
    a.imulImm(RAX, RAX, 0x01010101, false);
    a.movdXmm(RAX, 2);
    a.pshufdXmm(2, 2, 0);
    a.bind(loop);
    a.cmpRr(R9, R8, true);
    a.jccLabel(Cond::A, notFound);
    a.movRr(RCX, R8, true);
    a.subRr(RCX, R9, true);
    a.cmpImm(RCX, 15, true);
    a.jccLabel(Cond::L, tail);
    a.movRr(RDX, R10, true);
    a.addRr(RDX, R9, true);
    a.movdquXmmLoad(0, RDX);
    a.pcmpeqbXmm(0, 2);
    a.pmovmskb(RAX, 0);
    a.testRr(RAX, false);
    a.jzLabel(advance);
    a.bsfRr(RAX, RAX);
    a.addRr(R9, RAX, true);
    a.movRr(RDX, R11, true);
    a.movRr(RCX, R10, true);
    a.addRr(RCX, R9, true);
    a.bind(tailCompare);
    a.movLoad8(RAX, RDX, 0);
    a.testRr(RAX, false);
    a.jzLabel(found);
    a.cmpAlMem(RCX, 0);
    a.jccLabel(Cond::NE, nextCandidate);
    a.incR(RDX, true);
    a.incR(RCX, true);
    a.jmpLabel(tailCompare);
    a.bind(nextCandidate);
    a.incR(R9, true);
    a.jmpLabel(loop);
    a.bind(advance);
    a.addImm(R9, 16, true);
    a.jmpLabel(loop);
    a.bind(tail);
    a.cmpRr(R9, R8, true);
    a.jccLabel(Cond::A, notFound);
    a.movRr(RDX, R11, true);
    a.movRr(RCX, R10, true);
    a.addRr(RCX, R9, true);
    a.bind(scalarCompare);
    a.movLoad8(RAX, RDX, 0);
    a.testRr(RAX, false);
    a.jzLabel(found);
    a.cmpAlMem(RCX, 0);
    a.jccLabel(Cond::NE, nextTail);
    a.incR(RDX, true);
    a.incR(RCX, true);
    a.jmpLabel(scalarCompare);
    a.bind(nextTail);
    a.incR(R9, true);
    a.jmpLabel(tail);
    a.bind(found);
    a.movRr(RAX, R9, false);
    a.ret();
    a.bind(notFound);
    a.movRi(RAX, 0xFFFFFFFFULL, false);
    a.ret();
}

void stringFind(x64::Assembler& a, Target target) {
    const auto arg0 = argReg(target, 0);
    const auto arg1 = argReg(target, 1);
    const auto arg2 = argReg(target, 2);
    const auto advanceLoop = a.newLabel();
    const auto advanceDone = a.newLabel();
    const auto searchLoop = a.newLabel();
    const auto hasMatch = a.newLabel();
    const auto noNulBlock = a.newLabel();
    const auto candidate = a.newLabel();
    const auto compareLoop = a.newLabel();
    const auto nextCandidate = a.newLabel();
    const auto advanceBlock = a.newLabel();
    const auto found = a.newLabel();
    const auto invalid = a.newLabel();
    a.movRr(R10, arg0, true);
    a.movRr(R11, arg1, true);
    a.movsxd(R9, arg2);
    a.testRr(R9, true);
    a.jccLabel(Cond::L, invalid);
    a.movRr(RAX, R10, true);
    a.movRr(RDX, R9, true);
    a.bind(advanceLoop);
    a.testRr(RDX, true);
    a.jzLabel(advanceDone);
    a.movLoad8(RCX, RAX, 0);
    a.testRr(RCX, false);
    a.jzLabel(invalid);
    a.incR(RAX, true);
    a.subImm(RDX, 1, true);
    a.jmpLabel(advanceLoop);
    a.bind(advanceDone);
    a.movLoad8(RAX, R11, 0);
    a.testRr(RAX, false);
    a.jzLabel(found);
    a.imulImm(RAX, RAX, 0x01010101, false);
    a.movdXmm(RAX, 2);
    a.pshufdXmm(2, 2, 0);
    a.pxorXmm(1, 1);
    a.bind(searchLoop);
    a.movRr(RCX, R10, true);
    a.addRr(RCX, R9, true);
    a.movRr(R8, RCX, true);
    a.andImm(R8, 15, false);
    a.movRr(RDX, RCX, true);
    a.andImm(RDX, -16, true);
    a.movdqaXmmLoad(0, RDX);
    a.movdqaXmm(3, 0);
    a.pcmpeqbXmm(0, 2);
    a.pmovmskb(RAX, 0);
    a.pcmpeqbXmm(3, 1);
    a.pmovmskb(RDX, 3);
    a.movRr(RCX, R8, false);
    a.shiftCl(x64::ShiftOp::Shr, RAX, false);
    a.shiftCl(x64::ShiftOp::Shr, RDX, false);
    a.testRr(RAX, false);
    a.jnzLabel(hasMatch);
    a.testRr(RDX, false);
    a.jnzLabel(invalid);
    a.jmpLabel(advanceBlock);
    a.bind(hasMatch);
    a.testRr(RDX, false);
    a.jzLabel(noNulBlock);
    a.bsfRr(RDX, RDX);
    a.bsfRr(RAX, RAX);
    a.cmpRr(RAX, RDX, true);
    a.jccLabel(Cond::A, invalid);
    a.jmpLabel(candidate);
    a.bind(noNulBlock);
    a.bsfRr(RAX, RAX);
    a.bind(candidate);
    a.addRr(R9, RAX, true);
    a.movRr(RCX, R10, true);
    a.addRr(RCX, R9, true);
    a.movRr(RDX, R11, true);
    a.bind(compareLoop);
    a.movLoad8(RAX, RDX, 0);
    a.testRr(RAX, false);
    a.jzLabel(found);
    a.cmpAlMem(RCX, 0);
    a.jccLabel(Cond::NE, nextCandidate);
    a.incR(RDX, true);
    a.incR(RCX, true);
    a.jmpLabel(compareLoop);
    a.bind(nextCandidate);
    a.incR(R9, true);
    a.jmpLabel(searchLoop);
    a.bind(advanceBlock);
    a.movRi(RAX, 16, true);
    a.subRr(RAX, R8, true);
    a.addRr(R9, RAX, true);
    a.jmpLabel(searchLoop);
    a.bind(found);
    a.movRr(RAX, R9, false);
    a.ret();
    a.bind(invalid);
    a.movRi(RAX, 0xFFFFFFFFULL, false);
    a.ret();
}

void bufferFind(x64::Assembler& a, Target target) {
    const auto arg0 = argReg(target, 0);
    const auto arg1 = argReg(target, 1);
    const auto arg2 = argReg(target, 2);
    const auto partScan = a.newLabel();
    const auto partDone = a.newLabel();
    const auto emptyPart = a.newLabel();
    const auto invalid = a.newLabel();
    const auto toSearch = a.newLabel();
    a.movRr(R10, arg0, true);
    a.movRr(R11, arg1, true);
    a.movsxd(R9, arg2);
    a.testRr(R9, true);
    a.jccLabel(Cond::L, invalid);
    a.movLoad(R8, R10, -8, true);
    a.cmpRr(R9, R8, true);
    a.jccLabel(Cond::A, invalid);
    a.movRr(RDX, R11, true);
    a.xorRr(RCX, RCX, true);
    a.bind(partScan);
    a.movLoad8(RAX, RDX, 0);
    a.testRr(RAX, false);
    a.jzLabel(partDone);
    a.incR(RDX, true);
    a.incR(RCX, true);
    a.jmpLabel(partScan);
    a.bind(partDone);
    a.testRr(RCX, true);
    a.jzLabel(emptyPart);
    a.movRr(RDX, R8, true);
    a.subRr(RDX, R9, true);
    a.cmpRr(RCX, RDX, true);
    a.jccLabel(Cond::A, invalid);
    a.subRr(R8, RCX, true);
    a.jmpShortLabel(toSearch);
    a.bind(emptyPart);
    a.movRr(RAX, R9, false);
    a.ret();
    a.bind(invalid);
    a.movRi(RAX, 0xFFFFFFFFULL, false);
    a.ret();
    a.bind(toSearch);
    findSearch(a);
}

void compareStrings(x64::Assembler& a, Target target, bool equal) {
    const auto left = argReg(target, 0);
    const auto right = argReg(target, 1);
    const auto byteLoop = a.newLabel();
    const auto wordLoop = a.newLabel();
    const auto advance = a.newLabel();
    const auto done = a.newLabel();
    a.pxorXmm(2, 2);
    a.bind(wordLoop);
    a.movRr(RAX, left, false);
    a.andEaxImm32(4095);
    a.cmpEaxImm32(4080);
    a.jccLabel(Cond::A, byteLoop);
    a.movRr(RAX, right, false);
    a.andEaxImm32(4095);
    a.cmpEaxImm32(4080);
    a.jccLabel(Cond::A, byteLoop);
    a.movdquXmmLoad(0, left);
    a.movdquXmmLoad(1, right);
    a.movdqaXmm(3, 0);
    a.pcmpeqbXmm(0, 1);
    a.pmovmskb(RAX, 0);
    a.cmpImm(RAX, 0xFFFF, false);
    a.jccLabel(Cond::NE, byteLoop);
    a.pcmpeqbXmm(3, 2);
    a.pmovmskb(RAX, 3);
    a.testRr(RAX, false);
    a.jzLabel(advance);
    a.xorRr(RAX, RAX, false);
    a.jmpLabel(done);
    a.bind(advance);
    a.lea(left, left, 16);
    a.lea(right, right, 16);
    a.jmpLabel(wordLoop);
    a.bind(byteLoop);
    a.movLoad8(RAX, left, 0);
    a.cmpAlMem(right, 0);
    a.jccShortLabel(Cond::NE, done);
    a.incR(left, true);
    a.incR(right, true);
    a.testRr(RAX, false);
    a.jccShortLabel(Cond::NE, byteLoop);
    a.bind(done);
    a.setccAl(equal ? Cond::E : Cond::NE);
    a.ret();
}

}

void boundsFail(x64::Assembler& a, Target target) {
    enterFrame(a, 32);
    fail(a, target, "buffer index out of bounds\n");
}

bool emitMemory(x64::Assembler& a, Target target, std::string_view symbol, bool shared) {
    if (symbol == "$Buffer.BoundsFail") {
        boundsFail(a, target);
    } else if (symbol == "$Buffer.New") {
        allocate(a, target, shared);
    } else if (symbol == "$Buffer.Drop") {
        release(a, target, shared);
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
    } else if (symbol == "$Str.StartsWith") {
        startsWith(a, target);
    } else if (symbol == "$Str.EndsWith") {
        endsWith(a, target);
    } else if (symbol == "$Str.Find") {
        stringFind(a, target);
    } else if (symbol == "$Buffer.Find") {
        bufferFind(a, target);
    } else if (symbol == "$Buffer.Compare") {
        bufferCompare(a, target);
    } else if (symbol == "$Buffer.Copy") {
        bufferCopy(a, target);
    } else if (symbol == "$Buffer.Move") {
        bufferMove(a, target);
    } else if (symbol == "$Str.ParseI64") {
        parseI64(a, target);
    } else if (symbol == "$Str.EqualIgnoreCase") {
        equalIgnoreCase(a, target);
    } else if (symbol == "$Str.Equal" || symbol == "$Str.NotEqual") {
        compareStrings(a, target, symbol == "$Str.Equal");
    } else {
        return false;
    }
    return true;
}

}
