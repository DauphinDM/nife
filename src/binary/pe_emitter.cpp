#include "binary/pe_emitter.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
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
constexpr std::uint32_t kDescriptorSize = 20;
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
    std::map<std::string_view, std::uint32_t> slots;
    std::uint32_t importDirectorySize = 0;
    std::uint32_t iatRva = 0;
    std::uint32_t thunkTableSize = 0;
    ByteBuffer idata;

    if (hasImports) {
        std::map<std::string_view, std::vector<std::string_view>> libraries;
        for (std::string_view key : module.imports) {
            const auto separator = key.find('!');
            if (key.empty() || key.find('\0') != key.npos || separator == 0 ||
                (separator != key.npos && (separator + 1 == key.size() || separator != key.rfind('!')))) {
                throw std::runtime_error("Invalid PE import");
            }
            const auto dll = separator == key.npos ? kKernel32Dll : key.substr(0, separator);
            libraries[dll].push_back(key);
        }

        importDirectorySize = static_cast<std::uint32_t>(libraries.size() + 1) * kDescriptorSize;
        const std::uint32_t iltRel = alignUp(importDirectorySize, 8);
        thunkTableSize = static_cast<std::uint32_t>(module.imports.size() + libraries.size()) * 8;
        const std::uint32_t iatRel = iltRel + thunkTableSize;
        iatRva = idataRva + iatRel;
        idata.zeroes(iatRel + thunkTableSize);

        auto currentRva = [&] { return idataRva + static_cast<std::uint32_t>(idata.size()); };
        auto writeName = [&](std::string_view name) {
            for (char c : name) idata.u8(static_cast<std::uint8_t>(c));
            idata.u8(0);
        };
        std::uint32_t descriptor = 0;
        std::uint32_t thunk = 0;
        for (const auto& [dll, keys] : libraries) {
            idata.patch_u32(descriptor, idataRva + iltRel + thunk);
            idata.patch_u32(descriptor + 16, iatRva + thunk);
            for (std::string_view key : keys) {
                slots.emplace(key, iatRva + thunk);
                idata.zeroes(idata.size() % 2);
                const std::uint32_t thunkNameRva = currentRva();
                idata.patch_u32(iltRel + thunk, thunkNameRva);
                idata.patch_u32(iatRel + thunk, thunkNameRva);
                idata.u16(0);
                const auto separator = key.find('!');
                writeName(separator == key.npos ? key : key.substr(separator + 1));
                thunk += 8;
            }
            thunk += 8;
            idata.zeroes(idata.size() % 2);
            idata.patch_u32(descriptor + 12, currentRva());
            writeName(dll);
            descriptor += kDescriptorSize;
        }
    }
    const bool hasData = !module.data.empty();
    std::uint32_t dataRva = 0;
    if (hasData) {
        if (module.data.size() > std::numeric_limits<std::uint32_t>::max() - kFileAlignment) {
            throw std::runtime_error("PE data section too large");
        }
        idata.zeroes((8 - idata.size() % 8) % 8);
        dataRva = idataRva + static_cast<std::uint32_t>(idata.size());
        idata.append(module.data);
    }
    const std::uint32_t idataRawSize = (hasImports || hasData)
        ? alignUp(static_cast<std::uint32_t>(idata.size()), kFileAlignment) : kFileAlignment;
    const std::uint32_t idataVirtualSize = idataRawSize;
    idata.zeroes(idataRawSize - idata.size());

    const bool hasEdata = module.shared;
    const std::uint32_t edataRva = hasEdata
        ? idataRva + alignUp(idataVirtualSize, kSectionAlignment) : 0;
    const std::uint32_t edataRawPtr = hasEdata ? idataRawPtr + idataRawSize : 0;
    ByteBuffer edata;
    std::uint32_t edataRawSize = 0;
    std::uint32_t edataVirtualSize = 0;
    std::uint32_t exportDirectorySize = 0;
    std::uint32_t relocRva = 0;
    if (hasEdata) {
        std::map<std::string, std::uint32_t> exportMap;
        for (const auto& exp : module.exports) {
            if (exp.name.empty() || exp.name.find('\0') != std::string::npos) {
                throw std::runtime_error("invalid PE export name");
            }
            if (!exportMap.emplace(exp.name, exp.offset).second) {
                throw std::runtime_error("duplicate PE export: " + exp.name);
            }
        }
        if (exportMap.empty()) {
            throw std::runtime_error("PE shared library requires at least one export");
        }
        if (exportMap.size() > 65535) throw std::runtime_error("too many PE exports");
        const std::size_t count = exportMap.size();
        const std::size_t eatOffset = 40;
        const std::size_t namesOffset = eatOffset + count * 4;
        const std::size_t ordinalsOffset = namesOffset + count * 4;
        const std::size_t stringsOffset = alignUp(static_cast<std::uint32_t>(ordinalsOffset + count * 2), 4);
        edata.zeroes(stringsOffset);
        const std::string dllName = module.libraryName.empty() ? "nife.dll" : module.libraryName;
        if (dllName.find('\0') != std::string::npos) {
            throw std::runtime_error("invalid PE library name");
        }
        const std::uint32_t dllNameRva = edataRva + static_cast<std::uint32_t>(edata.size());
        for (char c : dllName) edata.u8(static_cast<std::uint8_t>(c));
        edata.u8(0);
        std::size_t index = 0;
        for (const auto& [name, offset] : exportMap) {
            const std::uint32_t nameRva = edataRva + static_cast<std::uint32_t>(edata.size());
            for (char c : name) edata.u8(static_cast<std::uint8_t>(c));
            edata.u8(0);
            edata.patch_u32(eatOffset + index * 4, kTextRva + offset);
            edata.patch_u32(namesOffset + index * 4, nameRva);
            edata.patch_u16(ordinalsOffset + index * 2, static_cast<std::uint16_t>(index));
            index += 1;
        }
        edata.patch_u32(12, dllNameRva);
        edata.patch_u32(16, 1);
        edata.patch_u32(20, static_cast<std::uint32_t>(count));
        edata.patch_u32(24, static_cast<std::uint32_t>(count));
        edata.patch_u32(28, edataRva + static_cast<std::uint32_t>(eatOffset));
        edata.patch_u32(32, edataRva + static_cast<std::uint32_t>(namesOffset));
        edata.patch_u32(36, edataRva + static_cast<std::uint32_t>(ordinalsOffset));
        exportDirectorySize = static_cast<std::uint32_t>(edata.size());
        edata.zeroes(alignUp(static_cast<std::uint32_t>(edata.size()), 4) - edata.size());
        relocRva = edataRva + static_cast<std::uint32_t>(edata.size());
        edata.u32(kTextRva);
        edata.u32(12);
        edata.u32(0);
        edataRawSize = alignUp(static_cast<std::uint32_t>(edata.size()), kFileAlignment);
        edataVirtualSize = edataRawSize;
        edata.zeroes(edataRawSize - edata.size());
    }

    std::vector<std::uint8_t> text = module.text;
    for (const DataFixup& fixup : module.dataFixups) {
        const std::size_t offset = static_cast<std::size_t>(fixup.dispOffset);
        if (offset > text.size() || text.size() - offset < 4) {
            throw std::runtime_error("PE data fixup displacement offset out of range");
        }
        if (fixup.dataOffset >= module.data.size()) {
            throw std::runtime_error("PE data fixup target out of range");
        }
        const std::int64_t delta = static_cast<std::int64_t>(dataRva + fixup.dataOffset) -
                                   static_cast<std::int64_t>(kTextRva + fixup.dispOffset + 4);
        if (delta < std::numeric_limits<std::int32_t>::min() ||
            delta > std::numeric_limits<std::int32_t>::max()) {
            throw std::runtime_error("PE data fixup displacement out of range");
        }
        const auto value = static_cast<std::uint32_t>(static_cast<std::int32_t>(delta));
        for (std::uint32_t byte = 0; byte < 4; ++byte) {
            text[offset + byte] = static_cast<std::uint8_t>(value >> (8 * byte));
        }
    }
    for (const IatFixup& fixup : module.iatFixups) {
        const auto slot = slots.find(fixup.symbol);
        if (slot == slots.end()) {
            throw std::runtime_error("PE IAT fixup references unknown import: " + fixup.symbol);
        }
        const std::size_t offset = static_cast<std::size_t>(fixup.dispOffset);
        if (offset > text.size() || text.size() - offset < 4) {
            throw std::runtime_error("PE IAT fixup displacement offset out of range");
        }
        const std::uint32_t nextRva = kTextRva + fixup.dispOffset + 4;
        const std::uint32_t displacement = slot->second - nextRva;
        if (displacement > std::numeric_limits<std::int32_t>::max()) {
            throw std::runtime_error("PE IAT fixup displacement out of range");
        }
        for (std::uint32_t byte = 0; byte < 4; ++byte) {
            text[offset + byte] = static_cast<std::uint8_t>(displacement >> (8 * byte));
        }
    }

    const std::uint32_t sizeOfImage = hasEdata
        ? edataRva + alignUp(edataVirtualSize, kSectionAlignment)
        : idataRva + alignUp(idataVirtualSize, kSectionAlignment);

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
    out.u16(hasEdata ? 3 : 2);
    out.u32(0);
    out.u32(0);
    out.u32(0);
    out.u16(0xF0);
    out.u16(hasEdata ? 0x2022 : 0x0023);

    out.u16(0x20B);
    out.u8(1);
    out.u8(0);
    out.u32(textRawSize);
    out.u32(idataRawSize + (hasEdata ? edataRawSize : 0));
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
    out.u16(module.shared ? 0x0140 : 0x0100);
    out.u64(0x100000);
    out.u64(0x1000);
    out.u64(0x100000);
    out.u64(0x1000);
    out.u32(0);
    out.u32(16);

    for (int i = 0; i < 16; ++i) {
        if (hasEdata && i == 0 && exportDirectorySize != 0) {
            out.u32(edataRva);
            out.u32(exportDirectorySize);
        } else if (hasImports && i == 1) {
            out.u32(idataRva);
            out.u32(importDirectorySize);
        } else if (hasEdata && i == 5) {
            out.u32(relocRva);
            out.u32(12);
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

    if (hasEdata) {
        writeSectionName(".edata");
        out.u32(edataVirtualSize);
        out.u32(edataRva);
        out.u32(edataRawSize);
        out.u32(edataRawPtr);
        out.u32(0);
        out.u32(0);
        out.u16(0);
        out.u16(0);
        out.u32(0x40000040u);
    }
    out.zeroes(kHeadersSize - static_cast<std::uint32_t>(out.size()));
    out.append(text);
    out.zeroes(textRawSize - textSize);
    out.append(idata.data());
    if (hasEdata) out.append(edata.data());
    return out.data();
}

}
