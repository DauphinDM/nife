#include "binary/elf_emitter.h"

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <vector>

#include "support/byte_buffer.h"

namespace nife {
namespace {

constexpr std::uint64_t kBaseAddress = 0x400000;
constexpr std::uint64_t kTextOffset = 0xB0;
constexpr std::uint64_t kPageSize = 0x1000;
constexpr std::uint64_t kTextAlign = 16;
constexpr std::uint64_t kHeaderSize = 64;
constexpr std::uint64_t kProgramHeaderSize = 56;
constexpr std::uint64_t kSectionHeaderSize = 64;
constexpr char kShstrtab[] = "\0.text\0.shstrtab";
constexpr std::uint64_t kShstrtabSize = 17;

std::uint64_t alignUp(std::uint64_t value, std::uint64_t alignment) {
    return (value + alignment - 1) / alignment * alignment;
}

}

std::vector<std::uint8_t> emit_elf(const MachineModule& module) {
    if (!module.iatFixups.empty()) {
        throw std::runtime_error("ELF output does not support IAT fixups");
    }

    const std::uint64_t textSize = static_cast<std::uint64_t>(module.text.size());
    const std::uint64_t textEnd = kTextOffset + textSize;
    const std::uint64_t shstrtabOffset = textEnd;
    const std::uint64_t sectionHeaderOffset = alignUp(shstrtabOffset + kShstrtabSize, 8);

    ByteBuffer out;
    out.u8(0x7F);
    out.u8('E');
    out.u8('L');
    out.u8('F');
    out.u8(2);
    out.u8(1);
    out.u8(1);
    out.u8(0);
    out.zeroes(8);
    out.u16(2);
    out.u16(62);
    out.u32(1);
    out.u64(kBaseAddress + kTextOffset);
    out.u64(kHeaderSize);
    out.u64(sectionHeaderOffset);
    out.u32(0);
    out.u16(kHeaderSize);
    out.u16(kProgramHeaderSize);
    out.u16(2);
    out.u16(kSectionHeaderSize);
    out.u16(3);
    out.u16(2);

    out.u32(1);
    out.u32(5);
    out.u64(0);
    out.u64(kBaseAddress);
    out.u64(kBaseAddress);
    out.u64(textEnd);
    out.u64(textEnd);
    out.u64(kPageSize);

    out.u32(0x6474E551u);
    out.u32(6);
    out.u64(0);
    out.u64(0);
    out.u64(0);
    out.u64(0);
    out.u64(0);
    out.u64(0x10);

    out.append(module.text);

    for (std::size_t i = 0; i < kShstrtabSize; ++i) {
        out.u8(static_cast<std::uint8_t>(kShstrtab[i]));
    }

    out.zeroes(static_cast<std::size_t>(sectionHeaderOffset - out.size()));

    out.zeroes(kSectionHeaderSize);

    out.u32(1);
    out.u32(1);
    out.u64(6);
    out.u64(kBaseAddress + kTextOffset);
    out.u64(kTextOffset);
    out.u64(textSize);
    out.u32(0);
    out.u32(0);
    out.u64(kTextAlign);
    out.u64(0);

    out.u32(7);
    out.u32(3);
    out.u64(0);
    out.u64(0);
    out.u64(shstrtabOffset);
    out.u64(kShstrtabSize);
    out.u32(0);
    out.u32(0);
    out.u64(1);
    out.u64(0);

    return out.data();
}

}
