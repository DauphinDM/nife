#include "codegen/runtime.h"

namespace nife {
namespace {

using x64::Assembler;
using x64::Cond;
using enum x64::Reg;

constexpr std::uint32_t eintr = 0xfffffffc;

void transfer(Assembler& a, Target target, bool write, bool once) {
    const bool windows = target == Target::WindowsX64;
    const auto handle = argReg(target, 0);
    const auto data = argReg(target, 1);
    const auto size = argReg(target, 2);
    const auto loop = a.newLabel();
    const auto success = a.newLabel();
    const auto failure = a.newLabel();
    const auto done = a.newLabel();
    enterFrame(a, windows ? 80 : 32);
    a.movStore(handle, RBP, -8, true);
    a.movStore(data, RBP, -16, true);
    a.movStore(size, RBP, -24, false);
    a.xorRr(RAX, RAX, false);
    a.movStore(RAX, RBP, -20, false);
    a.bind(loop);
    a.movLoad(size, RBP, -24, false);
    a.testRr(size, false);
    a.jzLabel(success);
    a.movLoad(handle, RBP, -8, true);
    a.movLoad(data, RBP, -16, true);
    if (windows) {
        a.lea(R9, RBP, -28);
        a.xorRr(RAX, RAX, false);
        a.movStore(RAX, RSP, 32, true);
        a.callIat(write ? "WriteFile" : "ReadFile");
        a.testRr(RAX, false);
        if (write) {
            a.jzLabel(failure);
        } else {
            const auto received = a.newLabel();
            a.jnzLabel(received);
            a.callIat("GetLastError");
            a.movRi(R10, 109, false);
            a.cmpRr(RAX, R10, false);
            a.jzLabel(success);
            a.movRi(R10, 38, false);
            a.cmpRr(RAX, R10, false);
            a.jnzLabel(failure);
            a.jmpLabel(success);
            a.bind(received);
        }
        a.movLoad(RAX, RBP, -28, false);
    } else {
        a.movRi(RAX, write ? 1 : 0, false);
        a.syscall();
        a.movRi(R10, eintr, false);
        a.cmpRr(RAX, R10, false);
        a.jzLabel(loop);
        a.testRr(RAX, true);
        a.jccLabel(Cond::L, failure);
    }
    a.testRr(RAX, false);
    a.jzLabel(write ? failure : success);
    if (once) {
        a.jmpLabel(done);
    } else {
        a.movLoad(R10, RBP, -16, true);
        a.addRr(R10, RAX, true);
        a.movStore(R10, RBP, -16, true);
        a.movLoad(R10, RBP, -24, false);
        a.subRr(R10, RAX, false);
        a.movStore(R10, RBP, -24, false);
        if (!write) {
            a.movLoad(R10, RBP, -20, false);
            a.addRr(R10, RAX, false);
            a.movStore(R10, RBP, -20, false);
        }
        a.jmpLabel(loop);
    }
    a.bind(success);
    if (write) a.movRi(RAX, 1, false);
    else a.movLoad(RAX, RBP, -20, false);
    a.jmpLabel(done);
    a.bind(failure);
    a.movRi(RAX, write ? 0 : 0xffffffff, false);
    a.bind(done);
    leaveFrame(a);
}

void openWindows(Assembler& a, bool write, std::uint32_t failure) {
    a.movStore(RCX, RBP, -24, true);
    auto convert = [&a](bool measure) {
        a.movRi(RCX, 65001, false);
        a.movRi(RDX, 8, false);
        a.movLoad(R8, RBP, -24, true);
        a.movRi(R9, 0xffffffff, false);
        if (measure) {
            a.xorRr(RAX, RAX, false);
            a.movStore(RAX, RSP, 32, true);
            a.movStore(RAX, RSP, 40, true);
        } else {
            a.movStore(RAX, RSP, 32, true);
            a.movLoad(R10, RBP, -28, false);
            a.movStore(R10, RSP, 40, true);
        }
        a.callIat("MultiByteToWideChar");
        a.testRr(RAX, false);
    };
    convert(true);
    a.jzLabel(failure);
    a.movRi(R10, 32768, false);
    a.cmpRr(RAX, R10, false);
    a.jccLabel(Cond::A, failure);
    a.movStore(RAX, RBP, -28, false);
    a.movRr(RCX, RAX, false);
    a.addRr(RCX, RAX, false);
    a.callSymbol("$Buffer.New");
    a.movStore(RAX, RBP, -40, true);
    convert(false);
    const auto release = a.newLabel();
    a.movRi(RAX, UINT64_MAX, true);
    a.jzLabel(release);
    a.movLoad(RCX, RBP, -40, true);
    a.movRi(RDX, write ? 0x40000000 : 0x80000000, false);
    a.movRi(R8, 1, false);
    a.xorRr(R9, R9, false);
    a.movRi(R10, write ? 2 : 3, false);
    a.movStore(R10, RSP, 32, true);
    a.movRi(R10, 128, false);
    a.movStore(R10, RSP, 40, true);
    a.movStore(R9, RSP, 48, true);
    a.callIat("CreateFileW");
    a.bind(release);
    a.movStore(RAX, RBP, -24, true);
    a.movLoad(RCX, RBP, -40, true);
    a.callSymbol("$Buffer.Drop");
    a.movLoad(RAX, RBP, -24, true);
    a.movRi(R10, UINT64_MAX, true);
    a.cmpRr(RAX, R10, true);
    a.jzLabel(failure);
}

void stdoutWrite(Assembler& a, Target target) {
    const bool windows = target == Target::WindowsX64;
    const auto data = argReg(target, 0);
    const auto count = argReg(target, 1);
    const auto success = a.newLabel();
    if (!windows) {
        const auto loop = a.newLabel();
        const auto notFull = a.newLabel();
        const auto failure = a.newLabel();
        a.testRr(count, true);
        a.jzLabel(success);
        a.movRr(RDX, count, true);
        a.movRr(RSI, data, true);
        a.movRi(RDI, 1, false);
        a.bind(loop);
        a.movRi(RAX, 1, false);
        a.syscall();
        a.cmpRr(RAX, RDX, true);
        a.jnzLabel(notFull);
        a.bind(success);
        a.movRi(RAX, 1, false);
        a.ret();
        a.bind(notFull);
        a.testRr(RAX, true);
        a.jccLabel(Cond::LE, failure);
        a.subRr(RDX, RAX, true);
        a.addRr(RSI, RAX, true);
        a.jmpLabel(loop);
        a.bind(failure);
        a.cmpImm(RAX, -4, true);
        a.jzLabel(loop);
        a.xorRr(RAX, RAX, false);
        a.ret();
        return;
    }
    const auto loop = a.newLabel();
    const auto failure = a.newLabel();
    const auto done = a.newLabel();
    enterFrame(a, 80);
    a.movStore(data, RBP, -16, true);
    a.movStore(count, RBP, -24, false);
    a.testRr(count, false);
    a.jzLabel(success);
    a.movRi(RCX, 0xfffffff5u, false);
    a.callIat("GetStdHandle");
    a.movStore(RAX, RBP, -8, true);
    a.bind(loop);
    a.movLoad(R8, RBP, -24, false);
    a.testRr(R8, false);
    a.jzLabel(success);
    a.movLoad(RCX, RBP, -8, true);
    a.movLoad(RDX, RBP, -16, true);
    a.lea(R9, RBP, -28);
    a.xorRr(RAX, RAX, false);
    a.movStore(RAX, RSP, 32, true);
    a.callIat("WriteFile");
    a.testRr(RAX, false);
    a.jzLabel(failure);
    a.movLoad(RAX, RBP, -28, false);
    a.testRr(RAX, false);
    a.jzLabel(failure);
    a.movLoad(R10, RBP, -16, true);
    a.addRr(R10, RAX, true);
    a.movStore(R10, RBP, -16, true);
    a.movLoad(R10, RBP, -24, false);
    a.subRr(R10, RAX, false);
    a.movStore(R10, RBP, -24, false);
    a.jmpLabel(loop);
    a.bind(success);
    a.movRi(RAX, 1, false);
    a.jmpLabel(done);
    a.bind(failure);
    a.movRi(RAX, 0, false);
    a.bind(done);
    leaveFrame(a);
}

enum class Stream { File, Stdin, Stdout, Stderr };

void io(Assembler& a, Target target, Stream stream, bool write, bool buffer) {
    const bool windows = target == Target::WindowsX64;
    const bool file = stream == Stream::File;
    const auto first = argReg(target, 0);
    const auto second = argReg(target, 1);
    const auto third = argReg(target, 2);
    const auto data = file ? second : first;
    const auto count = file ? third : second;
    const auto failure = a.newLabel();
    const auto done = a.newLabel();
    enterFrame(a, windows ? (file ? 96 : 48) : 32);
    a.movStore(data, RBP, -8, true);
    if (buffer) {
        a.movLoad(R10, data, -8, true);
        if (write) {
            a.movsxd(RAX, count);
            a.cmpRr(RAX, R10, true);
            a.jccLabel(Cond::A, failure);
        } else {
            a.movRr(count, R10, false);
        }
    } else if (stream == Stream::Stderr) {
        a.callSymbol("$Str.Length");
        a.movRr(count, RAX, false);
    }
    a.movStore(count, RBP, -12, false);
    if (!file && write && stream == Stream::Stdout) {
        a.movLoad(first, RBP, -8, true);
        a.movLoad(second, RBP, -12, false);
        a.callSymbol("$Io.Stdout");
    } else {
        if (file) {
            if (windows) {
                openWindows(a, write, failure);
            } else {
                const auto retry = a.newLabel();
                constexpr unsigned writeCreateTruncate = 01 | 0100 | 01000;
                a.movRi(RSI, write ? writeCreateTruncate : 0, false);
                a.movRi(RDX, 0666, false);
                a.bind(retry);
                a.movRi(RAX, 2, false);
                a.syscall();
                a.movRi(R10, eintr, false);
                a.cmpRr(RAX, R10, false);
                a.jzLabel(retry);
                a.testRr(RAX, true);
                a.jccLabel(Cond::L, failure);
                a.movStore(RAX, RBP, -24, true);
            }
            a.movRr(first, RAX, true);
        } else {
            const unsigned fd = stream == Stream::Stdin ? 0 : stream == Stream::Stdout ? 1 : 2;
            if (windows) {
                a.movRi(RCX, 0xfffffff6u - fd, false);
                a.callIat("GetStdHandle");
                a.movRr(RCX, RAX, true);
            } else {
                a.movRi(RDI, fd, false);
            }
        }
        a.movLoad(second, RBP, -8, true);
        a.movLoad(third, RBP, -12, false);
        a.callSymbol(write ? "$Io.WriteAll" : file ? "$Io.ReadAll" : "$Io.ReadOnce");
        if (file) {
            a.movStore(RAX, RBP, -12, false);
            a.movLoad(first, RBP, -24, true);
            if (windows) {
                a.callIat("CloseHandle");
                a.testRr(RAX, false);
                a.jzLabel(failure);
            } else {
                a.movRi(RAX, 3, false);
                a.syscall();
                a.testRr(RAX, true);
                a.jnzLabel(failure);
            }
            a.movLoad(RAX, RBP, -12, false);
        }
    }
    a.jmpLabel(done);
    a.bind(failure);
    a.movRi(RAX, write ? 0 : 0xffffffff, false);
    a.bind(done);
    leaveFrame(a);
}

void decimal(Assembler& a, Target target, std::string_view type, bool newline, std::int32_t stack) {
    const auto first = argReg(target, 0);
    const auto second = argReg(target, 1);
    const bool isSigned = type.front() == 'i';
    auto pair = [&a]() {
        a.imulImm(RCX, R8, 205, false);
        a.shiftImm(x64::ShiftOp::Shr, RCX, 11, false);
        a.imulImm(RAX, RCX, 10, false);
        a.subRr(R8, RAX, false);
        a.addImm(RCX, '0', false);
        a.addImm(R8, '0', false);
        a.lea(R10, R10, -2);
        a.movStore8(RCX, R10, 0);
        a.movStore8(R8, R10, 1);
    };
    const auto check = a.newLabel();
    const auto loop = a.newLabel();
    const auto tail = a.newLabel();
    const auto skipZero = a.newLabel();
    const auto ready = a.newLabel();
    if (type == "i32") a.movsxd(RAX, first);
    else a.movRr(RAX, first, type != "u32");
    if (newline) {
        a.movRi(R8, 10, false);
        a.movStore8(R8, RSP, stack - 1);
        a.lea(R10, RSP, stack - 1);
    } else {
        a.lea(R10, RSP, stack);
    }
    a.movRi(R9, 0x28F5C28F5C28F5C3ULL, true);
    if (isSigned) {
        a.movRr(R11, RAX, true);
        a.testRr(RAX, true);
        a.jccLabel(Cond::GE, check);
        a.negR(RAX, true);
    }
    a.bind(check);
    a.cmpImm(RAX, 100, true);
    a.jccLabel(Cond::B, tail);
    a.bind(loop);
    a.movRr(R8, RAX, true);
    a.shiftImm(x64::ShiftOp::Shr, RAX, 2, true);
    a.mulR(R9, true);
    a.shiftImm(x64::ShiftOp::Shr, RDX, 2, true);
    a.imulImm(RAX, RDX, 100, true);
    a.subRr(R8, RAX, true);
    pair();
    a.movRr(RAX, RDX, true);
    a.cmpImm(RAX, 100, true);
    a.jccLabel(Cond::AE, loop);
    a.bind(tail);
    const auto pairTail = a.newLabel();
    a.cmpImm(RAX, 10, false);
    a.jccLabel(Cond::AE, pairTail);
    a.addImm(RAX, '0', false);
    a.lea(R10, R10, -1);
    a.movStore8(RAX, R10, 0);
    a.jmpLabel(skipZero);
    a.bind(pairTail);
    a.movRr(R8, RAX, true);
    pair();
    a.bind(skipZero);
    if (isSigned) {
        a.testRr(R11, true);
        a.jccLabel(Cond::GE, ready);
        a.lea(R10, R10, -1);
        a.movRi(RAX, '-', false);
        a.movStore8(RAX, R10, 0);
    }
    a.bind(ready);
    a.movRr(first, R10, true);
    a.lea(second, RSP, stack);
    a.subRr(second, R10, true);
}

bool print(Assembler& a, Target target, std::string_view symbol) {
    constexpr std::string_view writePrefix = "$Console.Write.";
    constexpr std::string_view linePrefix = "$Console.WriteLine.";
    const bool newline = symbol == "$Console.WriteLine";
    const bool line = symbol.starts_with(linePrefix);
    if (!newline && !line && !symbol.starts_with(writePrefix)) return false;
    const auto type = symbol.substr(line ? linePrefix.size() : writePrefix.size());
    if (!newline && type != "str" && type != "bool" && type != "i32" && type != "u32"
        && type != "i64" && type != "u64") return false;
    const auto first = argReg(target, 0);
    const auto second = argReg(target, 1);
    const std::int32_t stack = target == Target::WindowsX64 ? 72 : 40;
    a.subRspImm32(static_cast<std::uint32_t>(stack));
    if (line) {
        const auto done = a.newLabel();
        if (type == "str") {
            a.callSymbol("$Console.Write.str");
            a.testRr(RAX, false);
            a.jzLabel(done);
            a.callSymbol("$Console.WriteLine");
        } else if (type == "bool") {
            const auto ready = a.newLabel();
            a.testRr(first, false);
            a.leaString(first, "false\n");
            a.movRi(second, 6, false);
            a.jzLabel(ready);
            a.leaString(first, "true\n");
            a.movRi(second, 5, false);
            a.bind(ready);
            a.callSymbol("$Io.Stdout");
        } else {
            decimal(a, target, type, true, stack);
            a.callSymbol("$Io.Stdout");
        }
        a.bind(done);
    } else {
        if (newline) {
            a.leaString(first, "\n");
            a.movRi(second, 1, false);
        } else if (type == "str") {
            a.movStore(first, RSP, stack - 8, true);
            a.callSymbol("$Str.Length");
            a.movLoad(first, RSP, stack - 8, true);
            a.movRr(second, RAX, false);
        } else if (type == "bool") {
            const auto ready = a.newLabel();
            a.testRr(first, false);
            a.leaString(first, "false");
            a.movRi(second, 5, false);
            a.jzLabel(ready);
            a.leaString(first, "true");
            a.movRi(second, 4, false);
            a.bind(ready);
        } else {
            decimal(a, target, type, false, stack);
        }
        a.callSymbol("$Io.Stdout");
    }
    a.lea(RSP, RSP, stack);
    a.ret();
    return true;
}

}

bool emitIo(x64::Assembler& a, Target target, std::string_view symbol) {
    if (symbol == "$Io.WriteAll") transfer(a, target, true, false);
    else if (symbol == "$Io.ReadOnce") transfer(a, target, false, true);
    else if (symbol == "$Io.ReadAll") transfer(a, target, false, false);
    else if (symbol == "$Io.Stdout") stdoutWrite(a, target);
    else if (symbol == "$Console.Read") io(a, target, Stream::Stdin, false, true);
    else if (symbol == "$Console.WriteBytes") io(a, target, Stream::Stdout, true, true);
    else if (symbol == "$Console.Error") io(a, target, Stream::Stderr, true, false);
    else if (symbol == "$File.Write") io(a, target, Stream::File, true, true);
    else if (symbol == "$File.Read") io(a, target, Stream::File, false, true);
    else return print(a, target, symbol);
    return true;
}

}
