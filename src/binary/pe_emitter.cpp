#include "binary/pe_emitter.h"

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "support/byte_buffer.h"

namespace nife {
namespace {

constexpr std::uint32_t kFileAlignment = 0x200;
constexpr std::uint32_t kSectionAlignment = 0x1000;
constexpr std::uint32_t kHeadersSize = 0x200;
constexpr std::uint32_t kTextRva = 0x1000;
constexpr std::uint32_t kImportDirectorySize = 0x28;
constexpr std::string_view kKernel32Dll = "kernel32.dll";

std::uint32_t alignUp(std::uint32_t value, std::uint32_t alignment) {
    return (value + alignment - 1) / alignment * alignment;
}

}

std::vector<std::uint8_t> emit_pe(const MachineModule& module) {
    if (module.imports.empty() && !module.iatFixups.empty()) {
        throw std::runtime_error("PE IAT fixups require non-empty imports");
    }

    const std::uint32_t textSize = static_cast<std::uint32_t>(module.text.size());
    const std::uint32_t textVirtualSize = alignUp(textSize, kFileAlignment);
    const std::uint32_t textRawSize = textVirtualSize;
    const std::uint32_t idataRva = kTextRva + alignUp(textVirtualSize, kSectionAlignment);
    const std::uint32_t idataRawPtr = kHeadersSize + textRawSize;

    const bool hasImports = !module.imports.empty();
    std::uint32_t iatRva = 0;
    std::uint32_t thunkTableSize = 0;
    std::uint32_t idataVirtualSize = 0;
    std::uint32_t idataRawSize = 0;
    ByteBuffer idata;

    if (hasImports) {
        const std::uint32_t importCount = static_cast<std::uint32_t>(module.imports.size());
        const std::uint32_t iltRel = 0x28;
        thunkTableSize = (importCount + 1) * 8;
        const std::uint32_t iatRel = iltRel + thunkTableSize;
        const std::uint32_t iltRva = idataRva + iltRel;
        iatRva = idataRva + iatRel;

        std::vector<std::uint32_t> hintNameRel;
        hintNameRel.reserve(importCount);
        std::uint32_t rel = iatRel + thunkTableSize;
        for (const std::string& name : module.imports) {
            hintNameRel.push_back(rel);
            const std::uint32_t entrySize = alignUp(static_cast<std::uint32_t>(name.size()) + 3, 2);
            rel += entrySize;
        }
        const std::uint32_t dllNameRel = rel;
        const std::uint32_t dllNameRva = idataRva + dllNameRel;
        const std::uint32_t idataContentSize =
            dllNameRel + static_cast<std::uint32_t>(kKernel32Dll.size()) + 1;
        idataRawSize = alignUp(idataContentSize, kFileAlignment);
        idataVirtualSize = idataRawSize;

        idata.u32(iltRva);
        idata.u32(0);
        idata.u32(0);
        idata.u32(dllNameRva);
        idata.u32(iatRva);
        idata.zeroes(20);

        for (std::uint32_t i = 0; i < importCount; ++i) {
            idata.u64(static_cast<std::uint64_t>(idataRva + hintNameRel[i]));
        }
        idata.u64(0);
        for (std::uint32_t i = 0; i < importCount; ++i) {
            idata.u64(static_cast<std::uint64_t>(idataRva + hintNameRel[i]));
        }
        idata.u64(0);

        for (std::uint32_t i = 0; i < importCount; ++i) {
            const std::string& name = module.imports[i];
            const std::uint32_t rawEntrySize = static_cast<std::uint32_t>(name.size()) + 3;
            const std::uint32_t paddedEntrySize = alignUp(rawEntrySize, 2);
            idata.u16(0);
            for (char c : name) {
                idata.u8(static_cast<std::uint8_t>(c));
            }
            idata.u8(0);
            idata.zeroes(paddedEntrySize - rawEntrySize);
        }

        for (char c : kKernel32Dll) {
            idata.u8(static_cast<std::uint8_t>(c));
        }
        idata.u8(0);
        idata.zeroes(idataRawSize - idata.size());
    } else {
        idataVirtualSize = kFileAlignment;
        idataRawSize = kFileAlignment;
        idata.zeroes(idataRawSize);
    }

    std::vector<std::uint8_t> text = module.text;
    for (const IatFixup& fixup : module.iatFixups) {
        std::size_t index = module.imports.size();
        for (std::size_t i = 0; i < module.imports.size(); ++i) {
            if (module.imports[i] == fixup.symbol) {
                index = i;
                break;
            }
        }
        if (index == module.imports.size()) {
            throw std::runtime_error("PE IAT fixup references unknown import: " + fixup.symbol);
        }
        const std::size_t offset = static_cast<std::size_t>(fixup.dispOffset);
        if (offset > text.size() || text.size() - offset < 4) {
            throw std::runtime_error("PE IAT fixup displacement offset out of range");
        }
        const std::uint32_t slotRva =
            iatRva + static_cast<std::uint32_t>(index * 8);
        const std::uint32_t nextRva = kTextRva + fixup.dispOffset + 4;
        const std::uint32_t displacement = slotRva - nextRva;
        for (std::uint32_t byte = 0; byte < 4; ++byte) {
            text[offset + byte] = static_cast<std::uint8_t>(displacement >> (8 * byte));
        }
    }

    const std::uint32_t sizeOfImage = idataRva + alignUp(idataVirtualSize, kSectionAlignment);

    ByteBuffer out;
    out.u8('M');
    out.u8('Z');
    out.zeroes(0x3A);
    out.u32(0x80);
    out.zeroes(0x40);

    out.u8('P');
    out.u8('E');
    out.u16(0);

    out.u16(0x8664);
    out.u16(2);
    out.u32(0);
    out.u32(0);
    out.u32(0);
    out.u16(0xF0);
    out.u16(0x0023);

    out.u16(0x20B);
    out.u8(1);
    out.u8(0);
    out.u32(textRawSize);
    out.u32(idataRawSize);
    out.u32(0);
    out.u32(kTextRva + module.entryOffset);
    out.u32(kTextRva);
    out.u64(0x140000000ULL);
    out.u32(kSectionAlignment);
    out.u32(kFileAlignment);
    out.u16(6);
    out.u16(0);
    out.u16(0);
    out.u16(0);
    out.u16(6);
    out.u16(0);
    out.u32(0);
    out.u32(sizeOfImage);
    out.u32(kHeadersSize);
    out.u32(0);
    out.u16(3);
    out.u16(0x0100);
    out.u64(0x100000);
    out.u64(0x1000);
    out.u64(0x100000);
    out.u64(0x1000);
    out.u32(0);
    out.u32(16);

    for (int i = 0; i < 16; ++i) {
        if (hasImports && i == 1) {
            out.u32(idataRva);
            out.u32(kImportDirectorySize);
        } else if (hasImports && i == 12) {
            out.u32(iatRva);
            out.u32(thunkTableSize);
        } else {
            out.u32(0);
            out.u32(0);
        }
    }

    auto writeSectionName = [&](std::string_view name) {
        for (std::size_t i = 0; i < 8; ++i) {
            out.u8(i < name.size() ? static_cast<std::uint8_t>(name[i]) : 0);
        }
    };

    writeSectionName(".text");
    out.u32(textVirtualSize);
    out.u32(kTextRva);
    out.u32(textRawSize);
    out.u32(kHeadersSize);
    out.u32(0);
    out.u32(0);
    out.u16(0);
    out.u16(0);
    out.u32(0x60000020u);

    writeSectionName(".idata");
    out.u32(idataVirtualSize);
    out.u32(idataRva);
    out.u32(idataRawSize);
    out.u32(idataRawPtr);
    out.u32(0);
    out.u32(0);
    out.u16(0);
    out.u16(0);
    out.u32(0xC0000040u);

    out.zeroes(kHeadersSize - static_cast<std::uint32_t>(out.size()));
    out.append(text);
    out.zeroes(textRawSize - textSize);
    out.append(idata.data());
    return out.data();
}

}
