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
                idata.patch_u32(iltRel + thunk, currentRva());
                idata.patch_u32(iatRel + thunk, currentRva());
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
    const std::uint32_t idataRawSize = hasImports
        ? alignUp(static_cast<std::uint32_t>(idata.size()), kFileAlignment) : kFileAlignment;
    const std::uint32_t idataVirtualSize = idataRawSize;
    idata.zeroes(idataRawSize - idata.size());

    std::vector<std::uint8_t> text = module.text;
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
            out.u32(importDirectorySize);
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
