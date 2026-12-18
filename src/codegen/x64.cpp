#include "codegen/x64.h"

#include <stdexcept>

namespace nife::x64 {

namespace {
int regNum(Reg r) { return static_cast<int>(r); }

int condCode(Cond c) {
    switch (c) {
        case Cond::E: return 0x94;
        case Cond::NE: return 0x95;
        case Cond::L: return 0x9C;
        case Cond::LE: return 0x9E;
        case Cond::G: return 0x9F;
        case Cond::GE: return 0x9D;
        case Cond::B: return 0x92;
        case Cond::BE: return 0x96;
        case Cond::A: return 0x97;
        case Cond::AE: return 0x93;
    }
    return 0x94;
}
}

void Assembler::u8(std::uint8_t v) { code.push_back(v); }

void Assembler::u32(std::uint32_t v) {
    for (int i = 0; i < 4; ++i) u8(static_cast<std::uint8_t>(v >> (8 * i)));
}

void Assembler::rex(bool w, bool r, bool x, bool b) {
    std::uint8_t v = 0x40;
    if (w) v |= 0x08;
    if (r) v |= 0x04;
    if (x) v |= 0x02;
    if (b) v |= 0x01;
    if (v != 0x40) u8(v);
}

void Assembler::modrmReg(int regField, int rmField) {
    u8(static_cast<std::uint8_t>(0xC0 | ((regField & 7) << 3) | (rmField & 7)));
}

void Assembler::modrmMem(int regField, Reg base, std::int32_t disp) {
    const int rm = regNum(base) & 7;
    u8(static_cast<std::uint8_t>(0x80 | ((regField & 7) << 3) | rm));
    if (rm == 4) u8(0x24);
    u32(static_cast<std::uint32_t>(disp));
}

void Assembler::patchU32(std::uint32_t offset, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) code[offset + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(v >> (8 * i));
}

std::uint32_t Assembler::newLabel() {
    labelOffsets_.push_back(0xFFFFFFFFu);
    return static_cast<std::uint32_t>(labelOffsets_.size() - 1);
}

void Assembler::bind(std::uint32_t label) {
    if (label >= labelOffsets_.size()) throw std::runtime_error("invalid label id");
    labelOffsets_[label] = static_cast<std::uint32_t>(code.size());
}

void Assembler::finalizeLabels() {
    for (const auto& f : labelFixups_) {
        if (f.label >= labelOffsets_.size() || labelOffsets_[f.label] == 0xFFFFFFFFu) {
            throw std::runtime_error("unbound x64 label");
        }
        const std::int64_t delta = static_cast<std::int64_t>(labelOffsets_[f.label]) -
                                   static_cast<std::int64_t>(f.dispOffset + 4);
        patchU32(f.dispOffset, static_cast<std::uint32_t>(static_cast<std::int32_t>(delta)));
    }
    labelFixups_.clear();
}

void Assembler::jmpLabel(std::uint32_t label) {
    u8(0xE9);
    const std::uint32_t off = static_cast<std::uint32_t>(code.size());
    u32(0);
    labelFixups_.push_back({off, label});
}

void Assembler::jzLabel(std::uint32_t label) { jccLabel(Cond::E, label); }
void Assembler::jnzLabel(std::uint32_t label) { jccLabel(Cond::NE, label); }

void Assembler::jccLabel(Cond cond, std::uint32_t label) {
    u8(0x0F);
    u8(static_cast<std::uint8_t>(condCode(cond) - 0x10));
    const std::uint32_t off = static_cast<std::uint32_t>(code.size());
    u32(0);
    labelFixups_.push_back({off, label});
}

void Assembler::callSymbol(const std::string& target) {
    u8(0xE8);
    const std::uint32_t off = static_cast<std::uint32_t>(code.size());
    u32(0);
    calls.push_back({off, target});
}

void Assembler::callIat(const std::string& symbol) {
    u8(0xFF);
    u8(0x15);
    const std::uint32_t off = static_cast<std::uint32_t>(code.size());
    u32(0);
    iatFixups.push_back({off, symbol});
}

void Assembler::leaSymbol(Reg dst, const std::string& symbol) {
    rex(true, (regNum(dst) & 8) != 0, false, false);
    u8(0x8D);
    u8(static_cast<std::uint8_t>(((regNum(dst) & 7) << 3) | 5));
    const auto off = static_cast<std::uint32_t>(code.size());
    u32(0);
    calls.push_back({off, symbol});
}

void Assembler::leaString(Reg dst, const std::string& value) {
    leaSymbol(dst, "$str:" + value);
}

void Assembler::pushRbp() { u8(0x55); }
void Assembler::popRbp() { u8(0x5D); }
void Assembler::pushReg(Reg r) {
    if ((regNum(r) & 8) != 0) u8(0x41);
    u8(static_cast<std::uint8_t>(0x50 + (regNum(r) & 7)));
}
void Assembler::popReg(Reg r) {
    if ((regNum(r) & 8) != 0) u8(0x41);
    u8(static_cast<std::uint8_t>(0x58 + (regNum(r) & 7)));
}
void Assembler::movRbpRsp() { u8(0x48); u8(0x89); u8(0xE5); }
void Assembler::movRspRbp() { u8(0x48); u8(0x89); u8(0xEC); }
void Assembler::ret() { u8(0xC3); }
void Assembler::ud2() { u8(0x0F); u8(0x0B); }
void Assembler::syscall() { u8(0x0F); u8(0x05); }

void Assembler::subRspImm8(std::uint8_t imm) {
    u8(0x48); u8(0x83); u8(0xEC); u8(imm);
}

void Assembler::subRspImm32(std::uint32_t imm) {
    u8(0x48); u8(0x81); u8(0xEC); u32(imm);
}

void Assembler::movRr(Reg dst, Reg src, bool is64) {
    rex(is64, (regNum(src) & 8) != 0, false, (regNum(dst) & 8) != 0);
    u8(0x89);
    modrmReg(regNum(src), regNum(dst));
}

void Assembler::movRi(Reg dst, std::uint64_t imm, bool is64) {
    rex(is64, false, false, (regNum(dst) & 8) != 0);
    u8(static_cast<std::uint8_t>(0xB8 + (regNum(dst) & 7)));
    if (is64) {
        for (int i = 0; i < 8; ++i) u8(static_cast<std::uint8_t>(imm >> (8 * i)));
    } else {
        u32(static_cast<std::uint32_t>(imm));
    }
}

void Assembler::movLoad(Reg dst, Reg base, std::int32_t disp, bool is64) {
    rex(is64, (regNum(dst) & 8) != 0, false, (regNum(base) & 8) != 0);
    u8(0x8B);
    modrmMem(regNum(dst), base, disp);
}

void Assembler::movStore(Reg src, Reg base, std::int32_t disp, bool is64) {
    rex(is64, (regNum(src) & 8) != 0, false, (regNum(base) & 8) != 0);
    u8(0x89);
    modrmMem(regNum(src), base, disp);
}

void Assembler::movLoad8(Reg dst, Reg base, std::int32_t disp) {
    rex(false, (regNum(dst) & 8) != 0, false, (regNum(base) & 8) != 0);
    u8(0x0F);
    u8(0xB6);
    modrmMem(regNum(dst), base, disp);
}

void Assembler::movStore8(Reg src, Reg base, std::int32_t disp) {
    const int s = regNum(src);
    if (s >= 4 && s < 8 && regNum(base) < 8) u8(0x40);
    else rex(false, (s & 8) != 0, false, (regNum(base) & 8) != 0);
    u8(0x88);
    modrmMem(s, base, disp);
}

void Assembler::lea(Reg dst, Reg base, std::int32_t disp) {
    rex(true, (regNum(dst) & 8) != 0, false, (regNum(base) & 8) != 0);
    u8(0x8D);
    modrmMem(regNum(dst), base, disp);
}

void Assembler::movsxd(Reg dst, Reg src) {
    rex(true, (regNum(dst) & 8) != 0, false, (regNum(src) & 8) != 0);
    u8(0x63);
    modrmReg(regNum(dst), regNum(src));
}

void Assembler::addRr(Reg dst, Reg src, bool is64) {
    rex(is64, (regNum(src) & 8) != 0, false, (regNum(dst) & 8) != 0);
    u8(0x01);
    modrmReg(regNum(src), regNum(dst));
}

void Assembler::subRr(Reg dst, Reg src, bool is64) {
    rex(is64, (regNum(src) & 8) != 0, false, (regNum(dst) & 8) != 0);
    u8(0x29);
    modrmReg(regNum(src), regNum(dst));
}

void Assembler::andRr(Reg dst, Reg src, bool is64) {
    rex(is64, (regNum(src) & 8) != 0, false, (regNum(dst) & 8) != 0);
    u8(0x21);
    modrmReg(regNum(src), regNum(dst));
}

void Assembler::orRr(Reg dst, Reg src, bool is64) {
    rex(is64, (regNum(src) & 8) != 0, false, (regNum(dst) & 8) != 0);
    u8(0x09);
    modrmReg(regNum(src), regNum(dst));
}

void Assembler::xorRr(Reg dst, Reg src, bool is64) {
    rex(is64, (regNum(src) & 8) != 0, false, (regNum(dst) & 8) != 0);
    u8(0x31);
    modrmReg(regNum(src), regNum(dst));
}

void Assembler::cmpRr(Reg dst, Reg src, bool is64) {
    rex(is64, (regNum(src) & 8) != 0, false, (regNum(dst) & 8) != 0);
    u8(0x39);
    modrmReg(regNum(src), regNum(dst));
}

void Assembler::testRr(Reg r, bool is64) {
    rex(is64, (regNum(r) & 8) != 0, false, (regNum(r) & 8) != 0);
    u8(0x85);
    modrmReg(regNum(r), regNum(r));
}

void Assembler::imulRr(Reg dst, Reg src, bool is64) {
    rex(is64, (regNum(dst) & 8) != 0, false, (regNum(src) & 8) != 0);
    u8(0x0F);
    u8(0xAF);
    modrmReg(regNum(dst), regNum(src));
}

void Assembler::cqo() { u8(0x48); u8(0x99); }
void Assembler::cdq() { u8(0x99); }

void Assembler::idivR(Reg src, bool is64) {
    rex(is64, false, false, (regNum(src) & 8) != 0);
    u8(0xF7);
    modrmReg(7, regNum(src));
}

void Assembler::divR(Reg src, bool is64) {
    rex(is64, false, false, (regNum(src) & 8) != 0);
    u8(0xF7);
    modrmReg(6, regNum(src));
}

void Assembler::negR(Reg dst, bool is64) {
    rex(is64, false, false, (regNum(dst) & 8) != 0);
    u8(0xF7);
    modrmReg(3, regNum(dst));
}

void Assembler::notR(Reg dst, bool is64) {
    rex(is64, false, false, (regNum(dst) & 8) != 0);
    u8(0xF7);
    modrmReg(2, regNum(dst));
}

void Assembler::shiftCl(ShiftOp op, Reg dst, bool is64) {
    int ext = 4;
    if (op == ShiftOp::Shr) ext = 5;
    if (op == ShiftOp::Sar) ext = 7;
    rex(is64, false, false, (regNum(dst) & 8) != 0);
    u8(0xD3);
    modrmReg(ext, regNum(dst));
}

void Assembler::setccAl(Cond cond) {
    u8(0x0F);
    u8(static_cast<std::uint8_t>(condCode(cond)));
    u8(0xC0);
    u8(0x0F);
    u8(0xB6);
    u8(0xC0);
}

void Assembler::xorEaxImm32(std::uint32_t imm) {
    u8(0x35);
    u32(imm);
}

}
