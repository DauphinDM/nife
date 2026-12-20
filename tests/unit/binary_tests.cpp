#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "binary/elf_emitter.h"
#include "codegen/x64.h"
#include "binary/pe_emitter.h"
#include "machine/module.h"

namespace {

int failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        std::cerr << "FAIL: " << what << '\n';
        ++failures;
    }
}

void checkEq(std::uint64_t actual, std::uint64_t expected, const char* what) {
    if (actual != expected) {
        std::cerr << "FAIL: " << what << " (got 0x" << std::hex << actual
                  << ", expected 0x" << expected << std::dec << ")\n";
        ++failures;
    }
}

std::uint64_t readLe(const std::vector<std::uint8_t>& data, std::size_t offset, std::size_t width) {
    if (offset > data.size() || width > data.size() - offset) {
        return 0;
    }
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < width; ++i) {
        value |= static_cast<std::uint64_t>(data[offset + i]) << (8 * i);
    }
    return value;
}

std::uint8_t readU8(const std::vector<std::uint8_t>& data, std::size_t offset) {
    return static_cast<std::uint8_t>(readLe(data, offset, 1));
}

std::uint16_t readU16(const std::vector<std::uint8_t>& data, std::size_t offset) {
    return static_cast<std::uint16_t>(readLe(data, offset, 2));
}

std::uint32_t readU32(const std::vector<std::uint8_t>& data, std::size_t offset) {
    return static_cast<std::uint32_t>(readLe(data, offset, 4));
}

std::int8_t readI8(const std::vector<std::uint8_t>& data, std::size_t offset) {
    return static_cast<std::int8_t>(readU8(data, offset));
}

std::int32_t readI32(const std::vector<std::uint8_t>& data, std::size_t offset) {
    return static_cast<std::int32_t>(readU32(data, offset));
}

std::uint64_t readU64(const std::vector<std::uint8_t>& data, std::size_t offset) {
    return readLe(data, offset, 8);
}

bool rangeEqual(const std::vector<std::uint8_t>& data, std::size_t offset, std::string_view expected) {
    if (offset > data.size() || expected.size() > data.size() - offset) {
        return false;
    }
    for (std::size_t i = 0; i < expected.size(); ++i) {
        if (data[offset + i] != static_cast<std::uint8_t>(expected[i])) {
            return false;
        }
    }
    return true;
}

bool rangeEqualBytes(const std::vector<std::uint8_t>& data, std::size_t offset,
                     const std::vector<std::uint8_t>& expected) {
    return rangeEqual(data, offset,
                      expected.empty()
                          ? std::string_view{}
                          : std::string_view(reinterpret_cast<const char*>(expected.data()), expected.size()));
}

bool allZero(const std::vector<std::uint8_t>& data, std::size_t offset, std::size_t count) {
    if (offset > data.size() || count > data.size() - offset) {
        return false;
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (data[offset + i] != 0) {
            return false;
        }
    }
    return true;
}

std::string readCString(const std::vector<std::uint8_t>& data, std::size_t offset) {
    std::string result;
    if (offset >= data.size()) {
        return result;
    }
    while (offset < data.size() && data[offset] != 0) {
        result.push_back(static_cast<char>(data[offset]));
        ++offset;
    }
    return result;
}

std::vector<std::uint8_t> makeText(std::size_t size) {
    std::vector<std::uint8_t> text(size);
    for (std::size_t i = 0; i < size; ++i) {
        text[i] = static_cast<std::uint8_t>((i * 37 + 11) & 0xFF);
    }
    return text;
}

std::uint32_t alignUp(std::uint32_t value, std::uint32_t alignment) {
    return (value + alignment - 1) / alignment * alignment;
}

std::size_t findImport(const nife::MachineModule& module, const std::string& symbol) {
    for (std::size_t i = 0; i < module.imports.size(); ++i) {
        if (module.imports[i] == symbol) {
            return i;
        }
    }
    return module.imports.size();
}

void checkBytes(const nife::x64::Assembler& a,
                std::initializer_list<std::uint8_t> expected, const char* what) {
    check(a.code == std::vector<std::uint8_t>(expected), what);
}

void testBitEncoders() {
    using namespace nife::x64;
    using enum nife::x64::Reg;
    {
        Assembler a;
        a.btrImm(RAX, 63, true);
        checkBytes(a, {0x48, 0x0F, 0xBA, 0xF0, 0x3F}, "BTR rax, 63");
    }
    {
        Assembler a;
        a.btrImm(R8, 63, true);
        checkBytes(a, {0x49, 0x0F, 0xBA, 0xF0, 0x3F}, "BTR r8, 63");
    }
    {
        Assembler a;
        a.btcImm(RAX, 63, true);
        checkBytes(a, {0x48, 0x0F, 0xBA, 0xF8, 0x3F}, "BTC rax, 63");
    }
    {
        Assembler a;
        a.btcImm(R8, 63, true);
        checkBytes(a, {0x49, 0x0F, 0xBA, 0xF8, 0x3F}, "BTC r8, 63");
    }
    {
        Assembler a;
        a.btcImm(RAX, 31, false);
        checkBytes(a, {0x0F, 0xBA, 0xF8, 0x1F}, "BTC eax, 31");
    }
    {
        Assembler a;
        a.btcImm(R8, 31, false);
        checkBytes(a, {0x41, 0x0F, 0xBA, 0xF8, 0x1F}, "BTC r8d, 31");
    }
    {
        Assembler a;
        a.bswap(RAX, false);
        checkBytes(a, {0x0F, 0xC8}, "BSWAP eax");
    }
    {
        Assembler a;
        a.bswap(RCX, false);
        checkBytes(a, {0x0F, 0xC9}, "BSWAP ecx");
    }
    {
        Assembler a;
        a.bswap(R8, false);
        checkBytes(a, {0x41, 0x0F, 0xC8}, "BSWAP r8d");
    }
    {
        Assembler a;
        a.bswap(RAX, true);
        checkBytes(a, {0x48, 0x0F, 0xC8}, "BSWAP rax");
    }
    {
        Assembler a;
        a.bswap(R8, true);
        checkBytes(a, {0x49, 0x0F, 0xC8}, "BSWAP r8");
    }
    {
        Assembler a;
        a.bswap(R15, true);
        checkBytes(a, {0x49, 0x0F, 0xCF}, "BSWAP r15");
    }
    {
        Assembler a;
        a.testImm(RAX, 3, false);
        checkBytes(a, {0xF7, 0xC0, 0x03, 0x00, 0x00, 0x00}, "TEST eax, 3");
    }
    {
        Assembler a;
        a.testImm(RBX, 3, false);
        checkBytes(a, {0xF7, 0xC3, 0x03, 0x00, 0x00, 0x00}, "TEST ebx, 3");
    }
    {
        Assembler a;
        a.testImm(RAX, 3, true);
        checkBytes(a, {0x48, 0xF7, 0xC0, 0x03, 0x00, 0x00, 0x00}, "TEST rax, 3");
    }
    {
        Assembler a;
        a.testImm(R8, -1, false);
        checkBytes(a, {0x41, 0xF7, 0xC0, 0xFF, 0xFF, 0xFF, 0xFF}, "TEST r8d, -1");
    }
    {
        Assembler a;
        a.testImm(R8, -1, true);
        checkBytes(a, {0x49, 0xF7, 0xC0, 0xFF, 0xFF, 0xFF, 0xFF}, "TEST r8, -1");
    }
    {
        Assembler a;
        a.movdquXmmLoad(0, RAX, 16);
        checkBytes(a, {0xF3, 0x0F, 0x6F, 0x40, 0x10}, "MOVDQU xmm0, [rax+16]");
    }
    {
        Assembler a;
        a.movdquXmmLoad(0, R10, 32);
        checkBytes(a, {0xF3, 0x41, 0x0F, 0x6F, 0x42, 0x20}, "MOVDQU xmm0, [r10+32]");
    }
    {
        Assembler a;
        a.movdquXmmStore(0, R11, 48);
        checkBytes(a, {0xF3, 0x41, 0x0F, 0x7F, 0x43, 0x30}, "MOVDQU [r11+48], xmm0");
    }
    {
        Assembler a;
        a.psubdXmm(0, 1);
        checkBytes(a, {0x66, 0x0F, 0xFA, 0xC1}, "PSUBD xmm0, xmm1");
    }
    {
        Assembler a;
        a.psubdXmm(8, 1);
        checkBytes(a, {0x66, 0x44, 0x0F, 0xFA, 0xC1}, "PSUBD xmm8, xmm1");
    }
    {
        Assembler a;
        a.pcmpeqdXmm(0, 1);
        checkBytes(a, {0x66, 0x0F, 0x76, 0xC1}, "PCMPEQD xmm0, xmm1");
    }
    {
        Assembler a;
        a.pcmpeqdXmm(0, 9);
        checkBytes(a, {0x66, 0x41, 0x0F, 0x76, 0xC1}, "PCMPEQD xmm0, xmm9");
    }
    {
        Assembler a;
        a.pandnXmm(2, 3);
        checkBytes(a, {0x66, 0x0F, 0xDF, 0xD3}, "PANDN xmm2, xmm3");
    }
    {
        Assembler a;
        a.pslldXmmImm(0, 2);
        checkBytes(a, {0x66, 0x0F, 0x72, 0xF0, 0x02}, "PSLLD xmm0, 2");
    }
    {
        Assembler a;
        a.psrldXmmImm(0, 8);
        checkBytes(a, {0x66, 0x0F, 0x72, 0xD0, 0x08}, "PSRLD xmm0, 8");
    }
    {
        Assembler a;
        a.psradXmmImm(0, 31);
        checkBytes(a, {0x66, 0x0F, 0x72, 0xE0, 0x1F}, "PSRAD xmm0, 31");
    }
    {
        Assembler a;
        a.psradXmmImm(8, 7);
        checkBytes(a, {0x66, 0x41, 0x0F, 0x72, 0xE0, 0x07}, "PSRAD xmm8, 7");
    }
}

void testIndexedEncoders() {
    using namespace nife::x64;
    using enum nife::x64::Reg;
    {
        Assembler a;
        a.movLoadIndexed8(RAX, R12, 0, R11);
        checkBytes(a, {0x43, 0x0F, 0xB6, 0x04, 0x1C}, "SIB base R12 mod0");
    }
    {
        Assembler a;
        a.movLoadIndexed8(RAX, RBP, 0, R11);
        checkBytes(a, {0x42, 0x0F, 0xB6, 0x44, 0x1D, 0x00}, "SIB base RBP disp0");
    }
    {
        Assembler a;
        a.movLoadIndexed(RAX, R13, R11, 0, true);
        checkBytes(a, {0x4B, 0x8B, 0x44, 0x1D, 0x00}, "SIB base R13 disp0 W");
    }
    {
        Assembler a;
        a.movLoadIndexed(RAX, RSP, R11, 0, false);
        checkBytes(a, {0x42, 0x8B, 0x04, 0x1C}, "SIB base RSP mod0");
    }
    {
        Assembler a;
        a.movLoadIndexed(RAX, RBX, R12, 0, false);
        checkBytes(a, {0x42, 0x8B, 0x04, 0x23}, "SIB index R12 REX.X");
    }
    {
        Assembler a;
        a.movLoad8Indexed(RAX, RBX, R12, 0);
        checkBytes(a, {0x42, 0x0F, 0xB6, 0x04, 0x23}, "SIB byte index R12");
    }
    {
        Assembler a;
        a.movLoadIndexed8(RDX, RBP, -64, RDX);
        Assembler b;
        b.movLoad8Indexed(RDX, RBP, RDX, -64);
        check(a.code == b.code, "movLoadIndexed8 wrapper matches movLoad8Indexed");
        checkBytes(a, {0x0F, 0xB6, 0x54, 0x15, 0xC0}, "movLoadIndexed8 caller bytes");
    }
    {
        Assembler a;
        a.movLoadIndexed(RAX, RBX, RCX, 0, false);
        checkBytes(a, {0x8B, 0x04, 0x0B}, "SIB disp0");
    }
    {
        Assembler a;
        a.movLoadIndexed(RAX, RBX, RCX, 1, false);
        checkBytes(a, {0x8B, 0x44, 0x0B, 0x01}, "SIB disp1");
    }
    {
        Assembler a;
        a.movLoadIndexed(RAX, RBX, RCX, -1, false);
        checkBytes(a, {0x8B, 0x44, 0x0B, 0xFF}, "SIB disp-1");
    }
    {
        Assembler a;
        a.movLoadIndexed(RAX, RBX, RCX, -128, false);
        checkBytes(a, {0x8B, 0x44, 0x0B, 0x80}, "SIB disp-128");
    }
    {
        Assembler a;
        a.movLoadIndexed(RAX, RBX, RCX, 127, false);
        checkBytes(a, {0x8B, 0x44, 0x0B, 0x7F}, "SIB disp127");
    }
    {
        Assembler a;
        a.movLoadIndexed(RAX, RBX, RCX, -129, false);
        checkBytes(a, {0x8B, 0x84, 0x0B, 0x7F, 0xFF, 0xFF, 0xFF}, "SIB disp-129");
    }
    {
        Assembler a;
        a.movLoadIndexed(RAX, RBX, RCX, 128, false);
        checkBytes(a, {0x8B, 0x84, 0x0B, 0x80, 0x00, 0x00, 0x00}, "SIB disp128");
    }
    {
        Assembler a;
        a.movStoreIndexed(RDX, RBP, RBX, 0, true);
        checkBytes(a, {0x48, 0x89, 0x54, 0x1D, 0x00}, "SIB store base RBP disp0 W");
    }
    {
        Assembler a;
        a.movLoadIndexed(R15, R14, R13, 0, true);
        checkBytes(a, {0x4F, 0x8B, 0x3C, 0x2E}, "SIB W/R/X/B load");
    }
    {
        Assembler a;
        a.movLoadIndexed(RAX, R15, R13, 0, true);
        checkBytes(a, {0x4B, 0x8B, 0x04, 0x2F}, "SIB base R15 load W");
    }
    {
        Assembler a;
        a.movLoadIndexed(RAX, RBX, R15, 0, true);
        checkBytes(a, {0x4A, 0x8B, 0x04, 0x3B}, "SIB index R15 load W");
    }
    {
        Assembler a;
        a.movStoreIndexed(RAX, R15, R13, 0, true);
        checkBytes(a, {0x4B, 0x89, 0x04, 0x2F}, "SIB base R15 store W");
    }
    {
        Assembler a;
        a.movStoreIndexed(RAX, RBX, R15, 0, true);
        checkBytes(a, {0x4A, 0x89, 0x04, 0x3B}, "SIB index R15 store W");
    }
    {
        Assembler a;
        a.movStoreIndexed(R9, R10, R11, 0, false);
        checkBytes(a, {0x47, 0x89, 0x0C, 0x1A}, "SIB R/X/B store");
    }
    {
        Assembler a;
        a.movLoad8Indexed(RSP, RBX, RCX, 0);
        checkBytes(a, {0x40, 0x0F, 0xB6, 0x24, 0x0B}, "SIB byte load low RSP");
    }
    {
        Assembler a;
        a.movLoad8Indexed(RBP, RBX, RCX, 0);
        checkBytes(a, {0x40, 0x0F, 0xB6, 0x2C, 0x0B}, "SIB byte load low RBP");
    }
    {
        Assembler a;
        a.movLoad8Indexed(RSI, RBX, RCX, 0);
        checkBytes(a, {0x40, 0x0F, 0xB6, 0x34, 0x0B}, "SIB byte load low RSI");
    }
    {
        Assembler a;
        a.movLoad8Indexed(RDI, RBX, RCX, 0);
        checkBytes(a, {0x40, 0x0F, 0xB6, 0x3C, 0x0B}, "SIB byte load low RDI");
    }
    {
        Assembler a;
        a.movStore8Indexed(RSP, RBX, RCX, 0);
        checkBytes(a, {0x40, 0x88, 0x24, 0x0B}, "SIB byte store low RSP");
    }
    {
        Assembler a;
        a.movStore8Indexed(RBP, RBX, RCX, 0);
        checkBytes(a, {0x40, 0x88, 0x2C, 0x0B}, "SIB byte store low RBP");
    }
    {
        Assembler a;
        a.movStore8Indexed(RSI, RBX, RCX, 0);
        checkBytes(a, {0x40, 0x88, 0x34, 0x0B}, "SIB byte store low RSI");
    }
    {
        Assembler a;
        a.movStore8Indexed(RDI, RBX, RCX, 0);
        checkBytes(a, {0x40, 0x88, 0x3C, 0x0B}, "SIB byte store low RDI");
    }
    {
        Assembler a;
        a.movLoad8Indexed(RSP, R12, RCX, 0);
        checkBytes(a, {0x41, 0x0F, 0xB6, 0x24, 0x0C}, "SIB byte load low RSP base R12");
    }
    {
        Assembler a;
        a.movLoadIndexed8(RSI, RBX, 0, RCX);
        checkBytes(a, {0x40, 0x0F, 0xB6, 0x34, 0x0B}, "SIB byte wrapper low RSI");
    }
    {
        Assembler a;
        bool threw = false;
        try {
            a.movLoadIndexed8(RAX, RBX, 0, RSP);
        } catch (const std::runtime_error&) {
            threw = true;
        }
        check(threw, "SIB rejects RSP index wrapper");
        check(a.code.empty(), "SIB RSP index emits nothing");
    }
    {
        Assembler a;
        bool threw = false;
        try {
            a.movLoadIndexed(RAX, RBX, RSP, 0, false);
        } catch (const std::runtime_error&) {
            threw = true;
        }
        check(threw, "SIB rejects RSP index load");
    }
    {
        Assembler a;
        bool threw = false;
        try {
            a.movStoreIndexed(RAX, RBX, RSP, 0, false);
        } catch (const std::runtime_error&) {
            threw = true;
        }
        check(threw, "SIB rejects RSP index store");
    }
    {
        Assembler a;
        bool threw = false;
        try {
            a.movLoad8Indexed(RAX, RBX, RSP, 0);
        } catch (const std::runtime_error&) {
            threw = true;
        }
        check(threw, "SIB rejects RSP index byte load");
    }
    {
        Assembler a;
        bool threw = false;
        try {
            a.movStore8Indexed(RAX, RBX, RSP, 0);
        } catch (const std::runtime_error&) {
            threw = true;
        }
        check(threw, "SIB rejects RSP index byte store");
    }
}

void testBranchRelaxation() {
    using namespace nife::x64;
    using enum nife::x64::Reg;
    auto fill = [](Assembler& a, int count) {
        for (int i = 0; i < count; ++i) a.ret();
    };

    for (int bytes : {127, 128, 129}) {
        Assembler a;
        const auto target = a.newLabel();
        a.jmpLabel(target);
        fill(a, bytes);
        a.bind(target);
        a.finalizeLabels();
        if (bytes <= 127) {
            checkEq(a.code.size(), static_cast<std::uint64_t>(bytes + 2), "forward jmp short size");
            checkEq(readU8(a.code, 0), 0xEB, "forward jmp short opcode");
            check(a.code.size() >= 2 && readI8(a.code, 1) == bytes, "forward jmp short displacement");
        } else {
            checkEq(a.code.size(), static_cast<std::uint64_t>(bytes + 5), "forward jmp long size");
            checkEq(readU8(a.code, 0), 0xE9, "forward jmp long opcode");
            check(readI32(a.code, 1) == bytes, "forward jmp long displacement");
        }
    }
    for (int bytes : {127, 128, 129}) {
        Assembler a;
        const auto target = a.newLabel();
        a.jccLabel(Cond::E, target);
        fill(a, bytes);
        a.bind(target);
        a.finalizeLabels();
        if (bytes <= 127) {
            checkEq(a.code.size(), static_cast<std::uint64_t>(bytes + 2), "forward jcc short size");
            checkEq(readU8(a.code, 0), 0x74, "forward jcc short opcode");
            check(a.code.size() >= 2 && readI8(a.code, 1) == bytes, "forward jcc short displacement");
        } else {
            checkEq(a.code.size(), static_cast<std::uint64_t>(bytes + 6), "forward jcc long size");
            checkEq(readU8(a.code, 0), 0x0F, "forward jcc long prefix");
            checkEq(readU8(a.code, 1), 0x84, "forward jcc long opcode");
            check(readI32(a.code, 2) == bytes, "forward jcc long displacement");
        }
    }

    for (int fillers : {125, 126, 127}) {
        Assembler a;
        const auto target = a.newLabel();
        a.bind(target);
        fill(a, fillers);
        a.jmpLabel(target);
        a.finalizeLabels();
        const int shortDelta = -(fillers + 2);
        if (shortDelta >= -128) {
            checkEq(a.code.size(), static_cast<std::uint64_t>(fillers + 2), "backward jmp short size");
            checkEq(readU8(a.code, static_cast<std::size_t>(fillers)), 0xEB, "backward jmp short opcode");
            check(readI8(a.code, static_cast<std::size_t>(fillers + 1)) == shortDelta,
                  "backward jmp short displacement");
        } else {
            checkEq(a.code.size(), static_cast<std::uint64_t>(fillers + 5), "backward jmp long size");
            checkEq(readU8(a.code, static_cast<std::size_t>(fillers)), 0xE9, "backward jmp long opcode");
            check(readI32(a.code, static_cast<std::size_t>(fillers + 1)) == -(fillers + 5),
                  "backward jmp long displacement");
        }
    }
    for (int fillers : {125, 126, 127}) {
        Assembler a;
        const auto target = a.newLabel();
        a.bind(target);
        fill(a, fillers);
        a.jccLabel(Cond::NE, target);
        a.finalizeLabels();
        const int shortDelta = -(fillers + 2);
        if (shortDelta >= -128) {
            checkEq(a.code.size(), static_cast<std::uint64_t>(fillers + 2), "backward jcc short size");
            checkEq(readU8(a.code, static_cast<std::size_t>(fillers)), 0x75, "backward jcc short opcode");
            check(readI8(a.code, static_cast<std::size_t>(fillers + 1)) == shortDelta,
                  "backward jcc short displacement");
        } else {
            checkEq(a.code.size(), static_cast<std::uint64_t>(fillers + 6), "backward jcc long size");
            checkEq(readU8(a.code, static_cast<std::size_t>(fillers)), 0x0F, "backward jcc long prefix");
            checkEq(readU8(a.code, static_cast<std::size_t>(fillers + 1)), 0x85, "backward jcc long opcode");
            check(readI32(a.code, static_cast<std::size_t>(fillers + 2)) == -(fillers + 6),
                  "backward jcc long displacement");
        }
    }
    {
        Assembler a;
        const auto loop = a.newLabel();
        a.bind(loop);
        a.jmpLabel(loop);
        a.finalizeLabels();
        checkBytes(a, {0xEB, 0xFE}, "self jmp relaxes to short");
    }

    {
        Assembler a;
        const auto next = a.newLabel();
        a.jmpLabel(next);
        a.bind(next);
        a.ret();
        a.finalizeLabels();
        checkBytes(a, {0xC3}, "jmp to next instruction removed");
    }
    {
        Assembler a;
        const auto next = a.newLabel();
        a.jmpShortLabel(next);
        a.bind(next);
        a.finalizeLabels();
        check(a.code.empty(), "short jmp to next instruction removed");
    }
    {
        Assembler a;
        const auto next = a.newLabel();
        a.jccLabel(Cond::NE, next);
        a.bind(next);
        a.finalizeLabels();
        checkBytes(a, {0x75, 0x00}, "jcc to next instruction shortens");
    }

    {
        Assembler a;
        const auto outerTarget = a.newLabel();
        const auto innerTarget = a.newLabel();
        a.jccLabel(Cond::NE, outerTarget);
        a.jmpLabel(innerTarget);
        a.ret();
        a.bind(innerTarget);
        fill(a, 124);
        a.bind(outerTarget);
        a.finalizeLabels();
        checkEq(a.code.size(), 129, "nested relaxations total size");
        check(rangeEqualBytes(a.code, 0, {0x75, 0x7F, 0xEB, 0x01, 0xC3}),
              "nested relaxation prefix bytes");
    }
    {
        Assembler a;
        const auto target = a.newLabel();
        const auto next = a.newLabel();
        a.jccLabel(Cond::NE, target);
        a.jmpLabel(next);
        a.bind(next);
        fill(a, 126);
        a.bind(target);
        a.finalizeLabels();
        checkEq(a.code.size(), 128, "removal enables relaxation size");
        check(rangeEqualBytes(a.code, 0, {0x75, 0x7E}),
              "removal enables relaxation prefix bytes");
    }

    {
        Assembler a;
        const auto skip = a.newLabel();
        const auto target = a.newLabel();
        a.jmpLabel(target);
        a.jmpLabel(skip);
        a.bind(skip);
        a.callSymbol("callee");
        a.callIat("libc.so.6!getpid");
        a.leaData(RAX, 24);
        a.bind(target);
        a.finalizeLabels();
        checkEq(a.code.size(), 20, "relaxation fixup total size");
        check(rangeEqualBytes(a.code, 0, {0xEB, 0x12}), "relaxation fixup branch bytes");
        checkEq(a.calls.size(), 1, "relaxation calls count");
        checkEq(a.calls.at(0).dispOffset, 3, "relaxation call offset");
        checkEq(readU8(a.code, 2), 0xE8, "relaxation call opcode");
        checkEq(a.iatFixups.size(), 1, "relaxation iat count");
        checkEq(a.iatFixups.at(0).dispOffset, 9, "relaxation iat offset");
        checkEq(readU8(a.code, 7), 0xFF, "relaxation iat prefix");
        checkEq(readU8(a.code, 8), 0x15, "relaxation iat opcode");
        checkEq(a.dataFixups.size(), 1, "relaxation data count");
        checkEq(a.dataFixups.at(0).dispOffset, 16, "relaxation data offset");
        checkEq(readU8(a.code, 13), 0x48, "relaxation data prefix");
        checkEq(readU8(a.code, 14), 0x8D, "relaxation data opcode");
        checkEq(readU8(a.code, 15), 0x05, "relaxation data modrm");
    }

    {
        Assembler a;
        const auto target = a.newLabel();
        a.jmpLabel(target);
        bool threw = false;
        try {
            a.finalizeLabels();
        } catch (const std::runtime_error&) {
            threw = true;
        }
        check(threw, "relaxed finalize rejects unbound label");
    }
    {
        Assembler a;
        const auto target = a.newLabel();
        a.bind(target);
        fill(a, 127);
        a.jccShortLabel(Cond::E, target);
        bool threw = false;
        try {
            a.finalizeLabels();
        } catch (const std::runtime_error&) {
            threw = true;
        }
        check(threw, "forced short branch still range checked");
        checkEq(a.code.size(), 129, "forced short rejection leaves code size");
    }
}

void testElf() {
    nife::MachineModule module;
    module.text = makeText(0x123);

    const std::vector<std::uint8_t> elf = nife::emit_elf(module);
    const std::size_t textOffset = 0xB0;
    const std::size_t shstrtabOffset = textOffset + module.text.size();
    const std::size_t shstrtabSize = 17;
    const std::size_t shoff = (shstrtabOffset + shstrtabSize + 7) & ~std::size_t(7);

    checkEq(elf.size(), shoff + 3 * 64, "ELF file size");
    checkEq(readU8(elf, 0), 0x7F, "ELF magic 0");
    checkEq(readU8(elf, 1), 'E', "ELF magic 1");
    checkEq(readU8(elf, 2), 'L', "ELF magic 2");
    checkEq(readU8(elf, 3), 'F', "ELF magic 3");
    checkEq(readU8(elf, 4), 2, "EI_CLASS");
    checkEq(readU8(elf, 5), 1, "EI_DATA");
    checkEq(readU8(elf, 6), 1, "EI_VERSION");
    checkEq(readU16(elf, 16), 2, "e_type");
    checkEq(readU16(elf, 18), 62, "e_machine");
    checkEq(readU32(elf, 20), 1, "e_version");
    checkEq(readU64(elf, 24), 0x4000B0ULL, "e_entry");
    checkEq(readU64(elf, 32), 64, "e_phoff");
    checkEq(readU64(elf, 40), shoff, "e_shoff");
    checkEq(readU32(elf, 48), 0, "e_flags");
    checkEq(readU16(elf, 52), 64, "e_ehsize");
    checkEq(readU16(elf, 54), 56, "e_phentsize");
    checkEq(readU16(elf, 56), 2, "e_phnum");
    checkEq(readU16(elf, 58), 64, "e_shentsize");
    checkEq(readU16(elf, 60), 3, "e_shnum");
    checkEq(readU16(elf, 62), 2, "e_shstrndx");

    const std::size_t ph0 = 64;
    const std::size_t ph1 = 64 + 56;
    checkEq(readU32(elf, ph0 + 0), 1, "PT_LOAD type");
    checkEq(readU32(elf, ph0 + 4), 5, "PT_LOAD flags");
    checkEq(readU64(elf, ph0 + 8), 0, "PT_LOAD offset");
    checkEq(readU64(elf, ph0 + 16), 0x400000ULL, "PT_LOAD vaddr");
    checkEq(readU64(elf, ph0 + 24), 0x400000ULL, "PT_LOAD paddr");
    checkEq(readU64(elf, ph0 + 32), textOffset + module.text.size(), "PT_LOAD filesz");
    checkEq(readU64(elf, ph0 + 40), textOffset + module.text.size(), "PT_LOAD memsz");
    checkEq(readU64(elf, ph0 + 48), 0x1000, "PT_LOAD align");
    checkEq(readU32(elf, ph1 + 0), 0x6474E551u, "PT_GNU_STACK type");
    checkEq(readU32(elf, ph1 + 4), 6, "PT_GNU_STACK flags");
    checkEq(readU64(elf, ph1 + 32), 0, "PT_GNU_STACK filesz");
    checkEq(readU64(elf, ph1 + 40), 0, "PT_GNU_STACK memsz");

    check(rangeEqualBytes(elf, textOffset, module.text), "ELF text bytes");
    const std::string_view expectedShstrtab("\0.text\0.shstrtab", 17);
    check(rangeEqual(elf, shstrtabOffset, expectedShstrtab), "ELF shstrtab contents");
    check(allZero(elf, shstrtabOffset + shstrtabSize, shoff - (shstrtabOffset + shstrtabSize)),
          "ELF section header padding zero");

    const std::size_t sh0 = shoff;
    const std::size_t sh1 = shoff + 64;
    const std::size_t sh2 = shoff + 128;
    check(allZero(elf, sh0, 64), "ELF null section header");

    checkEq(readU32(elf, sh1 + 0), 1, ".text sh_name");
    checkEq(readU32(elf, sh1 + 4), 1, ".text sh_type");
    checkEq(readU64(elf, sh1 + 8), 6, ".text sh_flags");
    checkEq(readU64(elf, sh1 + 16), 0x4000B0ULL, ".text sh_addr");
    checkEq(readU64(elf, sh1 + 24), textOffset, ".text sh_offset");
    checkEq(readU64(elf, sh1 + 32), module.text.size(), ".text sh_size");
    checkEq(readU32(elf, sh1 + 40), 0, ".text sh_link");
    checkEq(readU32(elf, sh1 + 44), 0, ".text sh_info");
    checkEq(readU64(elf, sh1 + 48), 16, ".text sh_addralign");
    checkEq(readU64(elf, sh1 + 56), 0, ".text sh_entsize");

    checkEq(readU32(elf, sh2 + 0), 7, ".shstrtab sh_name");
    checkEq(readU32(elf, sh2 + 4), 3, ".shstrtab sh_type");
    checkEq(readU64(elf, sh2 + 8), 0, ".shstrtab sh_flags");
    checkEq(readU64(elf, sh2 + 16), 0, ".shstrtab sh_addr");
    checkEq(readU64(elf, sh2 + 24), shstrtabOffset, ".shstrtab sh_offset");
    checkEq(readU64(elf, sh2 + 32), shstrtabSize, ".shstrtab sh_size");
    checkEq(readU32(elf, sh2 + 40), 0, ".shstrtab sh_link");
    checkEq(readU32(elf, sh2 + 44), 0, ".shstrtab sh_info");
    checkEq(readU64(elf, sh2 + 48), 1, ".shstrtab sh_addralign");
    checkEq(readU64(elf, sh2 + 56), 0, ".shstrtab sh_entsize");

    nife::MachineModule rejected = module;
    rejected.iatFixups.push_back({4, "ExitProcess"});
    bool threw = false;
    try {
        (void)nife::emit_elf(rejected);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    check(threw, "ELF rejects IAT fixups");
}

void testElfZeroData() {
    nife::MachineModule module;
    module.text = makeText(0x123);
    module.data.assign(16, 0);
    module.dataFixups = {{0x20, 0}};

    const std::vector<std::uint8_t> elf = nife::emit_elf(module);
    const std::size_t textOffset = 0xF0;
    const std::size_t dataAddress = 0x401000ULL;
    const std::size_t shstrtabOffset = textOffset + module.text.size();
    const std::size_t shstrtabSize = 1 + 6 + 5 + 10;
    const std::size_t shoff = (shstrtabOffset + shstrtabSize + 7) & ~std::size_t(7);
    checkEq(readU16(elf, 56), 3, "ELF zero-data program header count");
    checkEq(readU16(elf, 60), 4, "ELF zero-data section count");
    check(elf.size() < 0x2000, "ELF zero-data file avoids page padding");
    checkEq(readU64(elf, 40), shoff, "ELF zero-data section table offset");

    const std::size_t ph0 = 64;
    const std::size_t ph1 = 64 + 56;
    const std::size_t ph2 = 64 + 112;
    checkEq(readU32(elf, ph0 + 0), 1, "ELF zero-data text type");
    checkEq(readU32(elf, ph1 + 0), 1, "ELF zero-data bss type");
    checkEq(readU32(elf, ph1 + 4), 6, "ELF zero-data bss flags");
    checkEq(readU64(elf, ph1 + 8), 0, "ELF zero-data bss offset");
    checkEq(readU64(elf, ph1 + 16), dataAddress, "ELF zero-data bss vaddr");
    checkEq(readU64(elf, ph1 + 32), 0, "ELF zero-data bss filesz");
    checkEq(readU64(elf, ph1 + 40), 16, "ELF zero-data bss memsz");
    checkEq(readU64(elf, ph1 + 48), 0x1000, "ELF zero-data bss align");
    checkEq(readU32(elf, ph2 + 0), 0x6474E551u, "ELF zero-data stack type");

    const std::uint32_t delta = static_cast<std::uint32_t>(
        static_cast<std::int64_t>(dataAddress) -
        static_cast<std::int64_t>(0x400000 + textOffset + 0x20 + 4));
    checkEq(readU32(elf, textOffset + 0x20), delta, "ELF zero-data fixup");

    const std::size_t sh1 = shoff + 64;
    const std::size_t sh2 = shoff + 128;
    checkEq(readU32(elf, sh1 + 4), 1, "ELF zero-data .text type");
    checkEq(readU32(elf, sh2 + 0), 7, "ELF zero-data .bss name");
    checkEq(readU32(elf, sh2 + 4), 8, "ELF zero-data .bss type");
    checkEq(readU64(elf, sh2 + 8), 3, "ELF zero-data .bss flags");
    checkEq(readU64(elf, sh2 + 16), dataAddress, "ELF zero-data .bss addr");
    checkEq(readU64(elf, sh2 + 24), 0x1000, "ELF zero-data .bss offset");
    checkEq(readU64(elf, sh2 + 32), 16, "ELF zero-data .bss size");
    checkEq(readU64(elf, sh2 + 48), 8, "ELF zero-data .bss align");

    nife::MachineModule nonzero = module;
    nonzero.data[0] = 1;
    const std::vector<std::uint8_t> dataElf = nife::emit_elf(nonzero);
    check(dataElf.size() > elf.size(), "ELF nonzero data still uses file-backed .data");
    checkEq(readU64(dataElf, ph1 + 32), 16, "ELF nonzero data filesz");
    checkEq(readU64(dataElf, ph1 + 40), 16, "ELF nonzero data memsz");
}

void testPeWithImports() {
    nife::MachineModule module;
    module.text = makeText(0x1234);
    module.entryOffset = 0x345;
    module.imports = {"ExitProcess", "GetStdHandle", "WriteFile"};
    module.iatFixups = {
        {0x20, "GetStdHandle"},
        {0x180, "WriteFile"},
        {0x1200, "ExitProcess"},
    };

    const std::vector<std::uint8_t> pe = nife::emit_pe(module);
    const std::uint32_t textSize = static_cast<std::uint32_t>(module.text.size());
    const std::uint32_t textRawSize = alignUp(textSize, 0x200);
    const std::uint32_t idataRva = 0x1000 + alignUp(textRawSize, 0x1000);
    const std::uint32_t idataRawPtr = 0x200 + textRawSize;
    const std::uint32_t importCount = static_cast<std::uint32_t>(module.imports.size());
    const std::uint32_t thunkTableSize = (importCount + 1) * 8;
    const std::uint32_t iltRel = 0x28;
    const std::uint32_t iatRel = iltRel + thunkTableSize;
    const std::uint32_t iltRva = idataRva + iltRel;
    const std::uint32_t iatRva = idataRva + iatRel;

    std::vector<std::uint32_t> hintRel;
    hintRel.reserve(importCount);
    std::uint32_t rel = iatRel + thunkTableSize;
    for (const std::string& name : module.imports) {
        hintRel.push_back(rel);
        const std::uint32_t rawEntrySize = static_cast<std::uint32_t>(name.size()) + 3;
        rel += alignUp(rawEntrySize, 2);
    }
    const std::uint32_t dllNameRel = rel;
    const std::uint32_t idataContentSize = dllNameRel + 13;
    const std::uint32_t idataRawSize = alignUp(idataContentSize, 0x200);
    const std::uint32_t sizeOfImage = idataRva + alignUp(idataRawSize, 0x1000);

    checkEq(pe.size(), 0x200 + textRawSize + idataRawSize, "PE file size");
    checkEq(readU16(pe, 0), 0x5A4D, "DOS MZ");
    checkEq(readU32(pe, 0x3C), 0x80, "e_lfanew");
    check(allZero(pe, 2, 0x3A), "DOS header zeros");
    check(allZero(pe, 0x40, 0x40), "DOS stub zeros");
    check(rangeEqual(pe, 0x80, std::string_view("PE\0\0", 4)), "PE signature");

    checkEq(readU16(pe, 0x84), 0x8664, "COFF Machine");
    checkEq(readU16(pe, 0x86), 2, "COFF NumberOfSections");
    checkEq(readU32(pe, 0x88), 0, "COFF TimeDateStamp");
    checkEq(readU32(pe, 0x8C), 0, "COFF PointerToSymbolTable");
    checkEq(readU32(pe, 0x90), 0, "COFF NumberOfSymbols");
    checkEq(readU16(pe, 0x94), 0xF0, "COFF SizeOfOptionalHeader");
    checkEq(readU16(pe, 0x96), 0x0023, "COFF Characteristics");

    const std::size_t opt = 0x98;
    checkEq(readU16(pe, opt + 0x00), 0x20B, "Optional Magic");
    checkEq(readU8(pe, opt + 0x02), 1, "MajorLinkerVersion");
    checkEq(readU8(pe, opt + 0x03), 0, "MinorLinkerVersion");
    checkEq(readU32(pe, opt + 0x04), textRawSize, "SizeOfCode");
    checkEq(readU32(pe, opt + 0x08), idataRawSize, "SizeOfInitializedData");
    checkEq(readU32(pe, opt + 0x0C), 0, "SizeOfUninitializedData");
    checkEq(readU32(pe, opt + 0x10), 0x1345, "AddressOfEntryPoint");
    checkEq(readU32(pe, opt + 0x14), 0x1000, "BaseOfCode");
    checkEq(readU64(pe, opt + 0x18), 0x140000000ULL, "ImageBase");
    checkEq(readU32(pe, opt + 0x20), 0x1000, "SectionAlignment");
    checkEq(readU32(pe, opt + 0x24), 0x200, "FileAlignment");
    checkEq(readU16(pe, opt + 0x28), 6, "MajorOperatingSystemVersion");
    checkEq(readU16(pe, opt + 0x2A), 0, "MinorOperatingSystemVersion");
    checkEq(readU16(pe, opt + 0x2C), 0, "MajorImageVersion");
    checkEq(readU16(pe, opt + 0x2E), 0, "MinorImageVersion");
    checkEq(readU16(pe, opt + 0x30), 6, "MajorSubsystemVersion");
    checkEq(readU16(pe, opt + 0x32), 0, "MinorSubsystemVersion");
    checkEq(readU32(pe, opt + 0x34), 0, "Win32VersionValue");
    checkEq(readU32(pe, opt + 0x38), sizeOfImage, "SizeOfImage");
    checkEq(readU32(pe, opt + 0x3C), 0x200, "SizeOfHeaders");
    checkEq(readU32(pe, opt + 0x40), 0, "CheckSum");
    checkEq(readU16(pe, opt + 0x44), 3, "Subsystem");
    checkEq(readU16(pe, opt + 0x46), 0x0100, "DllCharacteristics");
    checkEq(readU64(pe, opt + 0x48), 0x100000, "SizeOfStackReserve");
    checkEq(readU64(pe, opt + 0x50), 0x1000, "SizeOfStackCommit");
    checkEq(readU64(pe, opt + 0x58), 0x100000, "SizeOfHeapReserve");
    checkEq(readU64(pe, opt + 0x60), 0x1000, "SizeOfHeapCommit");
    checkEq(readU32(pe, opt + 0x68), 0, "LoaderFlags");
    checkEq(readU32(pe, opt + 0x6C), 16, "NumberOfRvaAndSizes");

    const std::size_t dataDirectory = opt + 0x70;
    for (int i = 0; i < 16; ++i) {
        const std::size_t entry = dataDirectory + static_cast<std::size_t>(i) * 8;
        if (i == 1) {
            checkEq(readU32(pe, entry), idataRva, "Import directory RVA");
            checkEq(readU32(pe, entry + 4), 0x28, "Import directory size");
        } else if (i == 12) {
            checkEq(readU32(pe, entry), iatRva, "IAT directory RVA");
            checkEq(readU32(pe, entry + 4), thunkTableSize, "IAT directory size");
        } else {
            checkEq(readU32(pe, entry), 0, "Unused directory RVA");
            checkEq(readU32(pe, entry + 4), 0, "Unused directory size");
        }
    }

    const std::size_t textSection = 0x188;
    const std::size_t idataSection = 0x1B0;
    check(rangeEqual(pe, textSection, std::string_view(".text\0\0\0", 8)), ".text name");
    checkEq(readU32(pe, textSection + 8), textRawSize, ".text VirtualSize");
    checkEq(readU32(pe, textSection + 12), 0x1000, ".text VirtualAddress");
    checkEq(readU32(pe, textSection + 16), textRawSize, ".text SizeOfRawData");
    checkEq(readU32(pe, textSection + 20), 0x200, ".text PointerToRawData");
    checkEq(readU32(pe, textSection + 24), 0, ".text PointerToRelocations");
    checkEq(readU32(pe, textSection + 28), 0, ".text PointerToLinenumbers");
    checkEq(readU16(pe, textSection + 32), 0, ".text NumberOfRelocations");
    checkEq(readU16(pe, textSection + 34), 0, ".text NumberOfLinenumbers");
    checkEq(readU32(pe, textSection + 36), 0x60000020u, ".text Characteristics");

    check(rangeEqual(pe, idataSection, std::string_view(".idata\0\0", 8)), ".idata name");
    checkEq(readU32(pe, idataSection + 8), idataRawSize, ".idata VirtualSize");
    checkEq(readU32(pe, idataSection + 12), idataRva, ".idata VirtualAddress");
    checkEq(readU32(pe, idataSection + 16), idataRawSize, ".idata SizeOfRawData");
    checkEq(readU32(pe, idataSection + 20), idataRawPtr, ".idata PointerToRawData");
    checkEq(readU32(pe, idataSection + 24), 0, ".idata PointerToRelocations");
    checkEq(readU32(pe, idataSection + 28), 0, ".idata PointerToLinenumbers");
    checkEq(readU16(pe, idataSection + 32), 0, ".idata NumberOfRelocations");
    checkEq(readU16(pe, idataSection + 34), 0, ".idata NumberOfLinenumbers");
    checkEq(readU32(pe, idataSection + 36), 0xC0000040u, ".idata Characteristics");
    check(allZero(pe, 0x1D8, 0x200 - 0x1D8), "PE header padding zeros");

    const std::size_t textRawOffset = 0x200;
    bool textMismatch = false;
    for (std::size_t i = 0; i < textSize; ++i) {
        bool patched = false;
        for (const nife::IatFixup& fixup : module.iatFixups) {
            const std::size_t start = static_cast<std::size_t>(fixup.dispOffset);
            if (i >= start && i < start + 4) {
                patched = true;
                break;
            }
        }
        if (!patched && readU8(pe, textRawOffset + i) != module.text[i]) {
            textMismatch = true;
            break;
        }
    }
    check(!textMismatch, "PE text bytes preserved outside fixups");
    check(allZero(pe, textRawOffset + textSize, textRawSize - textSize), "PE text padding zeros");

    for (const nife::IatFixup& fixup : module.iatFixups) {
        const std::size_t index = findImport(module, fixup.symbol);
        const std::uint32_t slotRva = iatRva + static_cast<std::uint32_t>(index) * 8;
        const std::uint32_t nextRva = 0x1000 + fixup.dispOffset + 4;
        const std::uint32_t expected = slotRva - nextRva;
        checkEq(readU32(pe, textRawOffset + fixup.dispOffset), expected, "PE IAT displacement");
    }

    const std::size_t idataOffset = idataRawPtr;
    checkEq(readU32(pe, idataOffset + 0), iltRva, "Import OriginalFirstThunk");
    checkEq(readU32(pe, idataOffset + 4), 0, "Import TimeDateStamp");
    checkEq(readU32(pe, idataOffset + 8), 0, "Import ForwarderChain");
    checkEq(readU32(pe, idataOffset + 12), idataRva + dllNameRel, "Import Name");
    checkEq(readU32(pe, idataOffset + 16), iatRva, "Import FirstThunk");
    check(allZero(pe, idataOffset + 20, 20), "Null import descriptor");

    for (std::uint32_t i = 0; i < importCount; ++i) {
        checkEq(readU64(pe, idataOffset + iltRel + i * 8), idataRva + hintRel[i], "ILT thunk");
        checkEq(readU64(pe, idataOffset + iatRel + i * 8), idataRva + hintRel[i], "IAT thunk");
    }
    checkEq(readU64(pe, idataOffset + iltRel + importCount * 8), 0, "ILT terminator");
    checkEq(readU64(pe, idataOffset + iatRel + importCount * 8), 0, "IAT terminator");

    for (std::uint32_t i = 0; i < importCount; ++i) {
        const std::size_t entryOffset = idataOffset + hintRel[i];
        const std::string& name = module.imports[i];
        const std::size_t rawEntrySize = 2 + name.size() + 1;
        const std::size_t paddedEntrySize = (rawEntrySize + 1) & ~std::size_t(1);
        checkEq(readU16(pe, entryOffset), 0, "Hint/name hint");
        check(rangeEqual(pe, entryOffset + 2, name), "Hint/name symbol");
        checkEq(readU8(pe, entryOffset + 2 + name.size()), 0, "Hint/name terminator");
        check(allZero(pe, entryOffset + rawEntrySize, paddedEntrySize - rawEntrySize),
              "Hint/name padding");
    }

    const std::size_t dllNameOffset = idataOffset + dllNameRel;
    check(readCString(pe, dllNameOffset) == "kernel32.dll", "DLL name string");
    checkEq(readU8(pe, dllNameOffset + 12), 0, "DLL name terminator");
    check(allZero(pe, idataOffset + idataContentSize, idataRawSize - idataContentSize),
          "idata padding zeros");
}

void testPeWithoutImports() {
    nife::MachineModule module;
    module.text = makeText(0x30);
    module.entryOffset = 0;

    const std::vector<std::uint8_t> pe = nife::emit_pe(module);
    const std::size_t opt = 0x98;
    const std::size_t idataSection = 0x1B0;

    checkEq(pe.size(), 0x600, "PE no-import file size");
    checkEq(readU32(pe, 0x3C), 0x80, "PE no-import e_lfanew");
    checkEq(readU16(pe, 0x84), 0x8664, "PE no-import Machine");
    checkEq(readU16(pe, 0x86), 2, "PE no-import NumberOfSections");
    checkEq(readU16(pe, opt + 0x00), 0x20B, "PE no-import Magic");
    checkEq(readU32(pe, opt + 0x04), 0x200, "PE no-import SizeOfCode");
    checkEq(readU32(pe, opt + 0x08), 0x200, "PE no-import SizeOfInitializedData");
    checkEq(readU32(pe, opt + 0x10), 0x1000, "PE no-import AddressOfEntryPoint");
    checkEq(readU32(pe, opt + 0x38), 0x3000, "PE no-import SizeOfImage");

    for (int i = 0; i < 16; ++i) {
        const std::size_t entry = opt + 0x70 + static_cast<std::size_t>(i) * 8;
        checkEq(readU32(pe, entry), 0, "PE no-import directory RVA");
        checkEq(readU32(pe, entry + 4), 0, "PE no-import directory size");
    }

    check(rangeEqual(pe, idataSection, std::string_view(".idata\0\0", 8)),
          "PE no-import .idata name");
    checkEq(readU32(pe, idataSection + 8), 0x200, "PE no-import .idata VirtualSize");
    checkEq(readU32(pe, idataSection + 12), 0x2000, "PE no-import .idata VirtualAddress");
    checkEq(readU32(pe, idataSection + 16), 0x200, "PE no-import .idata SizeOfRawData");
    checkEq(readU32(pe, idataSection + 20), 0x400, "PE no-import .idata PointerToRawData");
    checkEq(readU32(pe, idataSection + 36), 0xC0000040u, "PE no-import .idata Characteristics");
    check(allZero(pe, 0x400, 0x200), "PE no-import .idata zeroed");
}

void testPeErrors() {
    nife::MachineModule base;
    base.text = makeText(0x20);

    {
        nife::MachineModule module = base;
        module.iatFixups = {{0, "ExitProcess"}};
        bool threw = false;
        try {
            (void)nife::emit_pe(module);
        } catch (const std::runtime_error&) {
            threw = true;
        }
        check(threw, "PE rejects IAT fixups without imports");
    }

    {
        nife::MachineModule module = base;
        module.imports = {"ExitProcess"};
        module.iatFixups = {{0, "Missing"}};
        bool threw = false;
        try {
            (void)nife::emit_pe(module);
        } catch (const std::runtime_error&) {
            threw = true;
        }
        check(threw, "PE rejects unknown import symbol");
    }

    {
        nife::MachineModule module = base;
        module.imports = {"ExitProcess"};
        module.iatFixups = {{static_cast<std::uint32_t>(module.text.size()), "ExitProcess"}};
        bool threw = false;
        try {
            (void)nife::emit_pe(module);
        } catch (const std::runtime_error&) {
            threw = true;
        }
        check(threw, "PE rejects fixup at end of text");
    }

    {
        nife::MachineModule module = base;
        module.imports = {"ExitProcess"};
        module.iatFixups = {{static_cast<std::uint32_t>(module.text.size() - 3), "ExitProcess"}};
        bool threw = false;
        try {
            (void)nife::emit_pe(module);
        } catch (const std::runtime_error&) {
            threw = true;
        }
        check(threw, "PE rejects truncated fixup at end of text");
    }

    {
        nife::MachineModule module = base;
        module.imports = {"ExitProcess"};
        const std::uint32_t dispOffset = static_cast<std::uint32_t>(module.text.size() - 4);
        module.iatFixups = {{dispOffset, "ExitProcess"}};
        const std::vector<std::uint8_t> pe = nife::emit_pe(module);
        const std::uint32_t iatRva = 0x2000 + 0x28 + 16;
        const std::uint32_t expected = iatRva - (0x1000 + dispOffset + 4);
        checkEq(readU32(pe, 0x200 + dispOffset), expected, "PE fixup at end of text");
    }
}

}

int main() {
    testBitEncoders();
    testIndexedEncoders();
    testBranchRelaxation();
    testElf();
    testElfZeroData();
    testPeWithImports();
    testPeWithoutImports();
    testPeErrors();
    if (failures != 0) {
        std::cerr << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "binary tests passed\n";
    return 0;
}
