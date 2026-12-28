#include "codegen/x64.h"

#include <algorithm>
#include <cstddef>
#include <stdexcept>
#include <utility>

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

void Assembler::rex(bool w, bool r, bool x, bool b, bool force) {
    std::uint8_t v = 0x40;
    if (w) v |= 0x08;
    if (r) v |= 0x04;
    if (x) v |= 0x02;
    if (b) v |= 0x01;
    if (v != 0x40 || force) u8(v);
}

void Assembler::modrmReg(int regField, int rmField) {
    u8(static_cast<std::uint8_t>(0xC0 | ((regField & 7) << 3) | (rmField & 7)));
}

void Assembler::modrmMem(int regField, Reg base, std::int32_t disp) {
    const int rm = regNum(base) & 7;
    int mod = 2;
    if (disp == 0 && rm != 5) mod = 0;
    else if (disp >= -128 && disp <= 127) mod = 1;
    u8(static_cast<std::uint8_t>((mod << 6) | ((regField & 7) << 3) | rm));
    if (rm == 4) u8(0x24);
    if (mod == 1) {
        u8(static_cast<std::uint8_t>(static_cast<std::int8_t>(disp)));
    } else if (mod == 2) {
        u32(static_cast<std::uint32_t>(disp));
    }
}

void Assembler::modrmSib(int regField, Reg base, Reg index, int scaleBits, std::int32_t disp) {
    if (index == Reg::RSP) throw std::runtime_error("x64 SIB index cannot be RSP");
    const int b = regNum(base);
    const int i = regNum(index);
    int mod = 2;
    if (disp == 0 && (b & 7) != 5) mod = 0;
    else if (disp >= -128 && disp <= 127) mod = 1;
    u8(static_cast<std::uint8_t>((mod << 6) | ((regField & 7) << 3) | 4));
    u8(static_cast<std::uint8_t>((scaleBits << 6) | ((i & 7) << 3) | (b & 7)));
    if (mod == 1) u8(static_cast<std::uint8_t>(static_cast<std::int8_t>(disp)));
    else if (mod == 2) u32(static_cast<std::uint32_t>(disp));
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
    for (;;) {
        struct Change {
            std::size_t index = 0;
            std::uint32_t start = 0;
            std::uint32_t oldSize = 0;
            std::uint32_t newSize = 0;
            std::uint8_t shortOpcode = 0;
            bool remove = false;
        };
        std::vector<Change> changes;
        for (std::size_t i = 0; i < labelFixups_.size(); ++i) {
            const auto& f = labelFixups_[i];
            if (f.label >= labelOffsets_.size() || labelOffsets_[f.label] == 0xFFFFFFFFu) continue;
            const auto target = static_cast<std::int64_t>(labelOffsets_[f.label]);
            const auto start = static_cast<std::int64_t>(f.startOffset);
            if (f.shortJump) {
                if (f.unconditional && target == start + 2) {
                    changes.push_back({i, f.startOffset, 2, 0, 0, true});
                }
                continue;
            }
            const std::int64_t oldSize = f.unconditional ? 5 : 6;
            if (f.unconditional && target == start + oldSize) {
                changes.push_back({i, f.startOffset, static_cast<std::uint32_t>(oldSize), 0, 0, true});
                continue;
            }
            if (target > start && target < start + oldSize) continue;
            std::int64_t delta = target - start - 2;
            if (target >= start + oldSize) delta -= oldSize - 2;
            if (delta >= -128 && delta <= 127) {
                changes.push_back({i, f.startOffset, static_cast<std::uint32_t>(oldSize), 2,
                                   f.shortOpcode, false});
            }
        }
        if (changes.empty()) break;
        std::sort(changes.begin(), changes.end(), [](const Change& a, const Change& b) {
            return a.start < b.start;
        });
        std::vector<std::uint32_t> ends;
        std::vector<std::uint32_t> deltas;
        ends.reserve(changes.size());
        deltas.reserve(changes.size());
        std::uint32_t total = 0;
        for (const auto& c : changes) {
            total += c.oldSize - c.newSize;
            ends.push_back(c.start + c.oldSize);
            deltas.push_back(total);
        }
        auto mapOffset = [&](std::uint32_t oldOffset) {
            if (oldOffset == 0xFFFFFFFFu) return oldOffset;
            const auto count = static_cast<std::size_t>(
                std::upper_bound(ends.begin(), ends.end(), oldOffset) - ends.begin());
            const auto delta = count == 0 ? std::uint32_t{0} : deltas[count - 1];
            return oldOffset - delta;
        };

        std::vector<std::uint8_t> nextCode;
        nextCode.reserve(code.size() - total);
        std::size_t cursor = 0;
        for (const auto& c : changes) {
            nextCode.insert(nextCode.end(),
                            code.begin() + static_cast<std::ptrdiff_t>(cursor),
                            code.begin() + static_cast<std::ptrdiff_t>(c.start));
            if (!c.remove) {
                nextCode.push_back(c.shortOpcode);
                nextCode.push_back(0);
            }
            cursor = static_cast<std::size_t>(c.start + c.oldSize);
        }
        nextCode.insert(nextCode.end(), code.begin() + static_cast<std::ptrdiff_t>(cursor), code.end());
        code = std::move(nextCode);

        for (auto& offset : labelOffsets_) {
            if (offset != 0xFFFFFFFFu) offset = mapOffset(offset);
        }
        for (auto& f : calls) f.dispOffset = mapOffset(f.dispOffset);
        for (auto& f : iatFixups) f.dispOffset = mapOffset(f.dispOffset);
        for (auto& f : dataFixups) f.dispOffset = mapOffset(f.dispOffset);

        std::vector<std::ptrdiff_t> changeFor(labelFixups_.size(), -1);
        for (std::size_t i = 0; i < changes.size(); ++i) {
            changeFor[changes[i].index] = static_cast<std::ptrdiff_t>(i);
        }
        std::vector<LabelFixup> nextFixups;
        nextFixups.reserve(labelFixups_.size());
        for (std::size_t i = 0; i < labelFixups_.size(); ++i) {
            auto f = labelFixups_[i];
            const auto changeIndex = changeFor[i];
            if (changeIndex >= 0) {
                const auto& c = changes[static_cast<std::size_t>(changeIndex)];
                if (c.remove) continue;
                f.startOffset = mapOffset(c.start);
                f.dispOffset = f.startOffset + 1;
                f.shortOpcode = c.shortOpcode;
                f.shortJump = true;
                nextFixups.push_back(f);
                continue;
            }
            f.startOffset = mapOffset(f.startOffset);
            f.dispOffset = mapOffset(f.dispOffset);
            nextFixups.push_back(f);
        }
        labelFixups_ = std::move(nextFixups);
    }
    for (const auto& f : labelFixups_) {
        if (f.label >= labelOffsets_.size() || labelOffsets_[f.label] == 0xFFFFFFFFu) {
            throw std::runtime_error("unbound x64 label");
        }
        if (f.shortJump) {
            const std::int64_t delta = static_cast<std::int64_t>(labelOffsets_[f.label]) -
                                       static_cast<std::int64_t>(f.dispOffset + 1);
            if (delta < -128 || delta > 127) {
                throw std::runtime_error("short x64 branch out of range");
            }
            code[f.dispOffset] = static_cast<std::uint8_t>(static_cast<std::int8_t>(delta));
            continue;
        }
        const std::int64_t delta = static_cast<std::int64_t>(labelOffsets_[f.label]) -
                                   static_cast<std::int64_t>(f.dispOffset + 4);
        patchU32(f.dispOffset, static_cast<std::uint32_t>(static_cast<std::int32_t>(delta)));
    }
    labelFixups_.clear();
}

void Assembler::jmpLabel(std::uint32_t label) {
    const auto start = static_cast<std::uint32_t>(code.size());
    u8(0xE9);
    const std::uint32_t off = static_cast<std::uint32_t>(code.size());
    u32(0);
    labelFixups_.push_back({start, off, label, 0xEB, false, true});
}

void Assembler::jmpShortLabel(std::uint32_t label) {
    const auto start = static_cast<std::uint32_t>(code.size());
    u8(0xEB);
    const std::uint32_t off = static_cast<std::uint32_t>(code.size());
    u8(0);
    labelFixups_.push_back({start, off, label, 0xEB, true, true});
}

void Assembler::jccShortLabel(Cond cond, std::uint32_t label) {
    const auto start = static_cast<std::uint32_t>(code.size());
    const auto shortOpcode = static_cast<std::uint8_t>(condCode(cond) - 0x20);
    u8(shortOpcode);
    const std::uint32_t off = static_cast<std::uint32_t>(code.size());
    u8(0);
    labelFixups_.push_back({start, off, label, shortOpcode, true, false});
}

void Assembler::jzLabel(std::uint32_t label) { jccLabel(Cond::E, label); }
void Assembler::jnzLabel(std::uint32_t label) { jccLabel(Cond::NE, label); }

void Assembler::jccLabel(Cond cond, std::uint32_t label) {
    const auto start = static_cast<std::uint32_t>(code.size());
    u8(0x0F);
    const auto shortOpcode = static_cast<std::uint8_t>(condCode(cond) - 0x20);
    u8(static_cast<std::uint8_t>(condCode(cond) - 0x10));
    const std::uint32_t off = static_cast<std::uint32_t>(code.size());
    u32(0);
    labelFixups_.push_back({start, off, label, shortOpcode, false, false});
}

void Assembler::callSymbol(const std::string& target) {
    u8(0xE8);
    const std::uint32_t off = static_cast<std::uint32_t>(code.size());
    u32(0);
    calls.push_back({off, target});
}

void Assembler::callReg(Reg target) {
    rex(false, false, false, (regNum(target) & 8) != 0);
    u8(0xFF);
    modrmReg(2, regNum(target));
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

void Assembler::leaData(Reg dst, std::uint32_t dataOffset) {
    rex(true, (regNum(dst) & 8) != 0, false, false);
    u8(0x8D);
    u8(static_cast<std::uint8_t>(((regNum(dst) & 7) << 3) | 5));
    const auto off = static_cast<std::uint32_t>(code.size());
    u32(0);
    dataFixups.push_back({off, dataOffset});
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
    u8(0x48);
    if (imm <= 127) {
        u8(0x83); u8(0xEC); u8(static_cast<std::uint8_t>(imm));
    } else {
        u8(0x81); u8(0xEC); u32(imm);
    }
}

void Assembler::movRr(Reg dst, Reg src, bool is64) {
    rex(is64, (regNum(src) & 8) != 0, false, (regNum(dst) & 8) != 0);
    u8(0x89);
    modrmReg(regNum(src), regNum(dst));
}

void Assembler::xchgStore(Reg src, Reg base, std::int32_t disp, bool is64) {
    rex(is64, (regNum(src) & 8) != 0, false, (regNum(base) & 8) != 0);
    u8(0x87);
    modrmMem(regNum(src), base, disp);
}

void Assembler::movRi(Reg dst, std::uint64_t imm, bool is64) {
    const bool high = (regNum(dst) & 8) != 0;
    if (!is64 || imm <= 0xFFFFFFFFULL) {
        rex(false, false, false, high);
        u8(static_cast<std::uint8_t>(0xB8 + (regNum(dst) & 7)));
        u32(static_cast<std::uint32_t>(imm));
        return;
    }
    const auto signedImm = static_cast<std::int64_t>(imm);
    if (signedImm >= -2147483648LL && signedImm <= 2147483647LL) {
        rex(true, false, false, high);
        u8(0xC7);
        modrmReg(0, regNum(dst));
        u32(static_cast<std::uint32_t>(imm));
        return;
    }
    rex(true, false, false, high);
    u8(static_cast<std::uint8_t>(0xB8 + (regNum(dst) & 7)));
    for (int i = 0; i < 8; ++i) u8(static_cast<std::uint8_t>(imm >> (8 * i)));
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

void Assembler::movLoad16(Reg dst, Reg base, std::int32_t disp) {
    rex(false, (regNum(dst) & 8) != 0, false, (regNum(base) & 8) != 0);
    u8(0x0F);
    u8(0xB7);
    modrmMem(regNum(dst), base, disp);
}

void Assembler::movLoadIndexed8(Reg dst, Reg base, std::int32_t disp, Reg index) {
    movLoad8Indexed(dst, base, index, disp);
}

void Assembler::movLoadIndexed(Reg dst, Reg base, Reg index, std::int32_t disp, bool is64) {
    const int d = regNum(dst);
    const int b = regNum(base);
    const int i = regNum(index);
    if (index == Reg::RSP) throw std::runtime_error("x64 SIB index cannot be RSP");
    rex(is64, (d & 8) != 0, (i & 8) != 0, (b & 8) != 0);
    u8(0x8B);
    modrmSib(d, base, index, 0, disp);
}

void Assembler::movStoreIndexed(Reg src, Reg base, Reg index, std::int32_t disp, bool is64) {
    const int s = regNum(src);
    const int b = regNum(base);
    const int i = regNum(index);
    if (index == Reg::RSP) throw std::runtime_error("x64 SIB index cannot be RSP");
    rex(is64, (s & 8) != 0, (i & 8) != 0, (b & 8) != 0);
    u8(0x89);
    modrmSib(s, base, index, 0, disp);
}

void Assembler::movLoad8Indexed(Reg dst, Reg base, Reg index, std::int32_t disp) {
    const int d = regNum(dst);
    const int b = regNum(base);
    const int i = regNum(index);
    if (index == Reg::RSP) throw std::runtime_error("x64 SIB index cannot be RSP");
    rex(false, (d & 8) != 0, (i & 8) != 0, (b & 8) != 0, d >= 4 && d < 8);
    u8(0x0F);
    u8(0xB6);
    modrmSib(d, base, index, 0, disp);
}

void Assembler::movStore8Indexed(Reg src, Reg base, Reg index, std::int32_t disp) {
    const int s = regNum(src);
    const int b = regNum(base);
    const int i = regNum(index);
    if (index == Reg::RSP) throw std::runtime_error("x64 SIB index cannot be RSP");
    rex(false, (s & 8) != 0, (i & 8) != 0, (b & 8) != 0, s >= 4 && s < 8);
    u8(0x88);
    modrmSib(s, base, index, 0, disp);
}

void Assembler::movStore8(Reg src, Reg base, std::int32_t disp) {
    const int s = regNum(src);
    if (s >= 4 && s < 8 && regNum(base) < 8) u8(0x40);
    else rex(false, (s & 8) != 0, false, (regNum(base) & 8) != 0);
    u8(0x88);
    modrmMem(s, base, disp);
}

void Assembler::movStore16(Reg src, Reg base, std::int32_t disp) {
    u8(0x66);
    rex(false, (regNum(src) & 8) != 0, false, (regNum(base) & 8) != 0);
    u8(0x89);
    modrmMem(regNum(src), base, disp);
}

void Assembler::cmpAlMem(Reg base, std::int32_t disp) {
    rex(false, false, false, (regNum(base) & 8) != 0);
    u8(0x3A);
    modrmMem(0, base, disp);
}

void Assembler::cmpClMem(Reg base, std::int32_t disp) {
    rex(false, false, false, (regNum(base) & 8) != 0);
    u8(0x3A);
    modrmMem(1, base, disp);
}

void Assembler::cmpRrMem(Reg lhs, Reg base, std::int32_t disp, bool is64) {
    rex(is64, (regNum(lhs) & 8) != 0, false, (regNum(base) & 8) != 0);
    u8(0x3B);
    modrmMem(regNum(lhs), base, disp);
}

void Assembler::incR(Reg dst, bool is64) {
    rex(is64, false, false, (regNum(dst) & 8) != 0);
    u8(0xFF);
    modrmReg(0, regNum(dst));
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

void Assembler::andEaxImm32(std::uint32_t imm) {
    u8(0x25);
    u32(imm);
}

void Assembler::cmpEaxImm32(std::uint32_t imm) {
    u8(0x3D);
    u32(imm);
}

void Assembler::addRr(Reg dst, Reg src, bool is64) {
    rex(is64, (regNum(src) & 8) != 0, false, (regNum(dst) & 8) != 0);
    u8(0x01);
    modrmReg(regNum(src), regNum(dst));
}

void Assembler::adcRr(Reg dst, Reg src, bool is64) {
    rex(is64, (regNum(src) & 8) != 0, false, (regNum(dst) & 8) != 0);
    u8(0x11);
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

void Assembler::testImm(Reg dst, std::int32_t imm, bool is64) {
    rex(is64, false, false, (regNum(dst) & 8) != 0);
    u8(0xF7);
    modrmReg(0, regNum(dst));
    u32(static_cast<std::uint32_t>(imm));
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

void Assembler::bitImm(Reg dst, int ext, std::uint8_t bit, bool is64) {
    rex(is64, false, false, (regNum(dst) & 8) != 0);
    u8(0x0F);
    u8(0xBA);
    modrmReg(ext, regNum(dst));
    u8(bit);
}

void Assembler::btcImm(Reg dst, std::uint8_t bit, bool is64) { bitImm(dst, 7, bit, is64); }
void Assembler::btrImm(Reg dst, std::uint8_t bit, bool is64) { bitImm(dst, 6, bit, is64); }

void Assembler::shiftCl(ShiftOp op, Reg dst, bool is64) {
    int ext = 4;
    if (op == ShiftOp::Shr) ext = 5;
    if (op == ShiftOp::Sar) ext = 7;
    rex(is64, false, false, (regNum(dst) & 8) != 0);
    u8(0xD3);
    modrmReg(ext, regNum(dst));
}

void Assembler::aluImm(Reg dst, int ext, std::int32_t imm, bool is64) {
    rex(is64, false, false, (regNum(dst) & 8) != 0);
    if (imm >= -128 && imm <= 127) {
        u8(0x83);
        modrmReg(ext, regNum(dst));
        u8(static_cast<std::uint8_t>(static_cast<std::int8_t>(imm)));
    } else {
        u8(0x81);
        modrmReg(ext, regNum(dst));
        u32(static_cast<std::uint32_t>(imm));
    }
}

void Assembler::addImm(Reg dst, std::int32_t imm, bool is64) { aluImm(dst, 0, imm, is64); }
void Assembler::orImm(Reg dst, std::int32_t imm, bool is64) { aluImm(dst, 1, imm, is64); }
void Assembler::andImm(Reg dst, std::int32_t imm, bool is64) { aluImm(dst, 4, imm, is64); }
void Assembler::subImm(Reg dst, std::int32_t imm, bool is64) { aluImm(dst, 5, imm, is64); }
void Assembler::xorImm(Reg dst, std::int32_t imm, bool is64) { aluImm(dst, 6, imm, is64); }
void Assembler::cmpImm(Reg dst, std::int32_t imm, bool is64) { aluImm(dst, 7, imm, is64); }

void Assembler::mulR(Reg src, bool is64) {
    rex(is64, false, false, (regNum(src) & 8) != 0);
    u8(0xF7);
    modrmReg(4, regNum(src));
}

void Assembler::imulImm(Reg dst, Reg src, std::int32_t imm, bool is64) {
    rex(is64, (regNum(dst) & 8) != 0, false, (regNum(src) & 8) != 0);
    if (imm >= -128 && imm <= 127) {
        u8(0x6B);
        modrmReg(regNum(dst), regNum(src));
        u8(static_cast<std::uint8_t>(static_cast<std::int8_t>(imm)));
    } else {
        u8(0x69);
        modrmReg(regNum(dst), regNum(src));
        u32(static_cast<std::uint32_t>(imm));
    }
}

void Assembler::shiftImm(ShiftOp op, Reg dst, std::uint8_t count, bool is64) {
    int ext = 4;
    if (op == ShiftOp::Shr) ext = 5;
    if (op == ShiftOp::Sar) ext = 7;
    rex(is64, false, false, (regNum(dst) & 8) != 0);
    u8(0xC1);
    modrmReg(ext, regNum(dst));
    u8(count);
}

void Assembler::bswap(Reg dst, bool is64) {
    rex(is64, false, false, (regNum(dst) & 8) != 0);
    u8(0x0F);
    u8(static_cast<std::uint8_t>(0xC8 + (regNum(dst) & 7)));
}

void Assembler::shrdImm(Reg dst, Reg src, std::uint8_t count) {
    rex(true, (regNum(src) & 8) != 0, false, (regNum(dst) & 8) != 0);
    u8(0x0F);
    u8(0xAC);
    modrmReg(regNum(src), regNum(dst));
    u8(count);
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


void Assembler::movdqaXmmLoad(unsigned xmm, Reg base) {
    u8(0x66);
    const auto baseNum = static_cast<unsigned>(base);
    const auto rexByte = static_cast<std::uint8_t>(0x40 | ((xmm >> 3) << 2) | ((baseNum >> 3) & 1));
    if (rexByte != 0x40) u8(rexByte);
    u8(0x0F);
    u8(0x6F);
    modrmMem(static_cast<int>(xmm), base, 0);
}

void Assembler::movdquXmmLoad(unsigned xmm, Reg base, std::int32_t disp) {
    u8(0xF3);
    const auto baseNum = static_cast<unsigned>(base);
    const auto rexByte = static_cast<std::uint8_t>(0x40 | ((xmm >> 3) << 2) | ((baseNum >> 3) & 1));
    if (rexByte != 0x40) u8(rexByte);
    u8(0x0F);
    u8(0x6F);
    modrmMem(static_cast<int>(xmm), base, disp);
}

void Assembler::movdquXmmStore(unsigned xmm, Reg base, std::int32_t disp) {
    u8(0xF3);
    const auto baseNum = static_cast<unsigned>(base);
    const auto rexByte = static_cast<std::uint8_t>(0x40 | ((xmm >> 3) << 2) | ((baseNum >> 3) & 1));
    if (rexByte != 0x40) u8(rexByte);
    u8(0x0F);
    u8(0x7F);
    modrmMem(static_cast<int>(xmm), base, disp);
}

void Assembler::movdqaXmm(unsigned dst, unsigned src) { packedReg(0x6F, dst, src); }

void Assembler::movdXmm(Reg src, unsigned xmm) {
    u8(0x66);
    const auto srcNum = static_cast<unsigned>(src);
    const auto rexByte = static_cast<std::uint8_t>(0x40 | ((xmm >> 3) << 2) | ((srcNum >> 3) & 1));
    if (rexByte != 0x40) u8(rexByte);
    u8(0x0F);
    u8(0x6E);
    modrmReg(xmm, srcNum);
}

void Assembler::packedReg(std::uint8_t opcode, unsigned dst, unsigned src) {
    u8(0x66);
    rex(false, (dst & 8) != 0, false, (src & 8) != 0);
    u8(0x0F);
    u8(opcode);
    modrmReg(dst, src);
}

void Assembler::movdFromXmm(Reg dst, unsigned xmm) { packedReg(0x7E, xmm, regNum(dst)); }
void Assembler::punpcklbwXmm(unsigned dst, unsigned src) { packedReg(0x60, dst, src); }
void Assembler::punpckhbwXmm(unsigned dst, unsigned src) { packedReg(0x68, dst, src); }
void Assembler::paddwXmm(unsigned dst, unsigned src) { packedReg(0xFD, dst, src); }
void Assembler::padddXmm(unsigned dst, unsigned src) { packedReg(0xFE, dst, src); }
void Assembler::paddqXmm(unsigned dst, unsigned src) { packedReg(0xD4, dst, src); }
void Assembler::porXmm(unsigned dst, unsigned src) { packedReg(0xEB, dst, src); }
void Assembler::psadbwXmm(unsigned dst, unsigned src) { packedReg(0xF6, dst, src); }
void Assembler::pmaddwdXmm(unsigned dst, unsigned src) { packedReg(0xF5, dst, src); }

void Assembler::pshufdXmm(unsigned dst, unsigned src, std::uint8_t imm) {
    u8(0x66);
    rex(false, (dst & 8) != 0, false, (src & 8) != 0);
    u8(0x0F);
    u8(0x70);
    modrmReg(dst, src);
    u8(imm);
}

void Assembler::pandXmm(unsigned dst, unsigned src) { packedReg(0xDB, dst, src); }

void Assembler::paddbXmm(unsigned dst, unsigned src) { packedReg(0xFC, dst, src); }

void Assembler::pcmpgtbXmm(unsigned dst, unsigned src) { packedReg(0x64, dst, src); }

void Assembler::pcmpgtdXmm(unsigned dst, unsigned src) { packedReg(0x66, dst, src); }

void Assembler::punpckldqXmm(unsigned dst, unsigned src) { packedReg(0x62, dst, src); }

void Assembler::punpckhdqXmm(unsigned dst, unsigned src) { packedReg(0x6A, dst, src); }

void Assembler::pxorXmm(unsigned dst, unsigned src) { packedReg(0xEF, dst, src); }

void Assembler::pcmpeqbXmm(unsigned dst, unsigned src) { packedReg(0x74, dst, src); }

void Assembler::pcmpeqdXmm(unsigned dst, unsigned src) { packedReg(0x76, dst, src); }

void Assembler::psubdXmm(unsigned dst, unsigned src) { packedReg(0xFA, dst, src); }

void Assembler::pandnXmm(unsigned dst, unsigned src) { packedReg(0xDF, dst, src); }

void Assembler::packedImmShift(int ext, unsigned dst, std::uint8_t count) {
    u8(0x66);
    rex(false, false, false, (dst & 8) != 0);
    u8(0x0F);
    u8(0x72);
    modrmReg(ext, static_cast<int>(dst));
    u8(count);
}

void Assembler::pslldXmmImm(unsigned dst, std::uint8_t count) {
    packedImmShift(6, dst, count);
}

void Assembler::psrldXmmImm(unsigned dst, std::uint8_t count) {
    packedImmShift(2, dst, count);
}

void Assembler::psradXmmImm(unsigned dst, std::uint8_t count) {
    packedImmShift(4, dst, count);
}

void Assembler::pmovmskb(Reg dst, unsigned xmm) {
    u8(0x66);
    const auto dstNum = static_cast<unsigned>(dst);
    const auto rexByte = static_cast<std::uint8_t>(0x40 | (((dstNum >> 3) & 1) << 2) | ((xmm >> 3) & 1));
    if (rexByte != 0x40) u8(rexByte);
    u8(0x0F);
    u8(0xD7);
    u8(static_cast<std::uint8_t>(0xC0 | ((dstNum & 7) << 3) | (xmm & 7)));
}

void Assembler::bsfRr(Reg dst, Reg src) {
    rex(false, (static_cast<unsigned>(dst) & 8) != 0, false, (static_cast<unsigned>(src) & 8) != 0);
    u8(0x0F);
    u8(0xBC);
    modrmReg(regNum(dst), regNum(src));
}

void Assembler::bsrRr(Reg dst, Reg src) {
    rex(false, (static_cast<unsigned>(dst) & 8) != 0, false, (static_cast<unsigned>(src) & 8) != 0);
    u8(0x0F);
    u8(0xBD);
    modrmReg(regNum(dst), regNum(src));
}
}
