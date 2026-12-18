#include "codegen/float.h"

#include <bit>
#include <stdexcept>

namespace nife {
namespace {

using enum x64::Reg;
using x64::Assembler;
using x64::Cond;

void moveBits(Assembler& a, unsigned xmm, x64::Reg reg, Type type, std::uint8_t opcode) {
    const auto index = static_cast<unsigned>(reg);
    a.code.push_back(0x66);
    const auto rex = 0x40u | (type == Type::F64 ? 8u : 0u) | (index >> 3);
    if (rex != 0x40) a.code.push_back(static_cast<std::uint8_t>(rex));
    const auto modrm = static_cast<std::uint8_t>(0xC0 | (xmm << 3) | (index & 7));
    a.code.insert(a.code.end(), {0x0F, opcode, modrm});
}

void scalar(Assembler& a, Type type, std::uint8_t opcode, std::uint8_t modrm, bool wide = false) {
    a.code.push_back(type == Type::F64 ? 0xF2 : 0xF3);
    if (wide) a.code.push_back(0x48);
    a.code.insert(a.code.end(), {0x0F, opcode, modrm});
}

void compareLimit(Assembler& a, Type type, double limit) {
    const auto bits = type == Type::F64 ? std::bit_cast<std::uint64_t>(limit)
                                        : std::bit_cast<std::uint32_t>(static_cast<float>(limit));
    a.movRi(RCX, bits, is64Bit(type));
    toXmm(a, 1, RCX, type);
    if (type == Type::F64) a.code.push_back(0x66);
    a.code.insert(a.code.end(), {0x0F, 0x2E, 0xC1});
}

void floatToInteger(Assembler& a, Type source, Type target) {
    const auto done = a.newLabel();
    const bool wide = is64Bit(target);
    const double bound = wide ? 0x1p63 : 0x1p31;
    const auto signBit = std::uint64_t{1} << (bitWidth(target) - 1);
    toXmm(a, 0, RAX, source);
    a.xorRr(RAX, RAX, false);
    if (isSigned(target)) {
        if (source == Type::F64) a.code.push_back(0x66);
        a.code.insert(a.code.end(), {0x0F, 0x2E, 0xC0});
        a.jccLabel(Cond::B, done);
        a.movRi(RAX, signBit, wide);
        compareLimit(a, source, -bound);
    } else {
        compareLimit(a, source, 0);
    }
    a.jccLabel(Cond::BE, done);

    a.movRi(RAX, isSigned(target) ? signBit - 1 : signBit * 2 - 1, wide);
    compareLimit(a, source, isSigned(target) ? bound : bound * 2);
    a.jccLabel(Cond::AE, done);
    if (target == Type::U64) {
        const auto low = a.newLabel();
        compareLimit(a, source, bound);
        a.jccLabel(Cond::B, low);
        scalar(a, source, 0x5C, 0xC1);
        scalar(a, source, 0x2C, 0xC0, true);
        a.movRi(RCX, signBit, true);
        a.orRr(RAX, RCX, true);
        a.jmpLabel(done);
        a.bind(low);
    }
    scalar(a, source, 0x2C, 0xC0, target != Type::I32);
    a.bind(done);
}

void integerToFloat(Assembler& a, Type source, Type target) {
    if (source == Type::U32) a.movRr(RAX, RAX, false);
    if (source != Type::U64) {
        scalar(a, target, 0x2A, 0xC0, source != Type::I32);
        return;
    }
    const auto low = a.newLabel();
    const auto done = a.newLabel();
    a.testRr(RAX, true);
    a.jccLabel(Cond::GE, low);
    a.movRi(RCX, 1, false);
    a.movRr(RDX, RAX, false);
    a.andRr(RDX, RCX, false);
    a.shiftCl(x64::ShiftOp::Shr, RAX, true);
    a.orRr(RAX, RDX, true);
    scalar(a, target, 0x2A, 0xC0, true);
    scalar(a, target, 0x58, 0xC0);
    a.jmpLabel(done);
    a.bind(low);
    scalar(a, target, 0x2A, 0xC0, true);
    a.bind(done);
}

}

void toXmm(x64::Assembler& a, unsigned xmm, x64::Reg src, Type type) {
    moveBits(a, xmm, src, type, 0x6E);
}

void fromXmm(x64::Assembler& a, x64::Reg dst, unsigned xmm, Type type) {
    moveBits(a, xmm, dst, type, 0x7E);
}

void emitFloatBinary(x64::Assembler& a, TokenKind op, Type type) {
    const bool reverse = op == TokenKind::Gt || op == TokenKind::Ge;
    toXmm(a, 0, reverse ? RCX : RAX, type);
    toXmm(a, 1, reverse ? RAX : RCX, type);
    int predicate = -1;
    switch (op) {
        case TokenKind::Plus: scalar(a, type, 0x58, 0xC1); break;
        case TokenKind::Minus: scalar(a, type, 0x5C, 0xC1); break;
        case TokenKind::Star: scalar(a, type, 0x59, 0xC1); break;
        case TokenKind::Slash: scalar(a, type, 0x5E, 0xC1); break;
        case TokenKind::EqEq: predicate = 0; break;
        case TokenKind::BangEq: predicate = 4; break;
        case TokenKind::Lt:
        case TokenKind::Gt: predicate = 1; break;
        case TokenKind::Le:
        case TokenKind::Ge: predicate = 2; break;
        default: throw std::runtime_error("invalid float operator");
    }
    if (predicate < 0) {
        fromXmm(a, RAX, 0, type);
    } else {
        scalar(a, type, 0xC2, 0xC1);
        a.code.push_back(static_cast<std::uint8_t>(predicate));
        fromXmm(a, RAX, 0, Type::F32);
        a.negR(RAX, false);
    }
}

void emitFloatCast(x64::Assembler& a, Type source, Type target) {
    if (source == target) return;
    if (!isFloat(target)) {
        floatToInteger(a, source, target);
        return;
    }
    if (isFloat(source)) {
        toXmm(a, 0, RAX, source);
        scalar(a, source, 0x5A, 0xC0);
    } else {
        integerToFloat(a, source, target);
    }
    fromXmm(a, RAX, 0, target);
}

}
