#include "binary/elf_emitter.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "support/byte_buffer.h"

namespace nife {
namespace {

constexpr std::uint64_t kBaseAddress = 0x400000;
constexpr std::size_t kPageSize = 0x1000;
constexpr std::size_t kTextAlign = 16;
constexpr std::size_t kHeaderSize = 64;
constexpr std::size_t kProgramHeaderSize = 56;
constexpr std::size_t kSectionHeaderSize = 64;
constexpr std::string_view kInterpreter = "/lib64/ld-linux-x86-64.so.2";
constexpr std::string_view kRunPath = "$ORIGIN";

std::size_t alignUp(std::size_t value, std::size_t alignment) {
    return (value + alignment - 1) / alignment * alignment;
}

std::uint32_t appendString(ByteBuffer& table, std::string_view value) {
    const auto offset = table.size();
    if (offset >= UINT32_MAX || value.size() >= UINT32_MAX - offset) {
        throw std::runtime_error("ELF string table too large");
    }
    for (char c : value) table.u8(static_cast<std::uint8_t>(c));
    table.u8(0);
    return static_cast<std::uint32_t>(offset);
}

struct Sections {
    ByteBuffer names;
    ByteBuffer headers;
    std::uint64_t baseAddress = kBaseAddress;

    explicit Sections(std::uint64_t base = kBaseAddress) : baseAddress(base) {
        names.u8(0);
        headers.zeroes(kSectionHeaderSize);
    }

    std::uint32_t add(std::string_view name, std::uint32_t type, std::uint64_t flags,
                      std::size_t offset, std::size_t size, std::size_t alignment,
                      std::size_t entrySize = 0, std::uint32_t link = 0, std::uint32_t info = 0) {
        const auto index = headers.size() / kSectionHeaderSize;
        headers.u32(appendString(names, name));
        headers.u32(type);
        headers.u64(flags);
        headers.u64(flags & 2 ? baseAddress + offset : 0);
        headers.u64(offset);
        headers.u64(size);
        headers.u32(link);
        headers.u32(info);
        headers.u64(alignment);
        headers.u64(entrySize);
        return static_cast<std::uint32_t>(index);
    }
};

struct DynamicLayout {
    std::size_t interpreter = 0;
    std::size_t readEnd = 0;
    std::size_t writable = 0;
    std::size_t dynamic = 0;
    std::size_t dynamicSize = 0;
};

DynamicLayout emitImports(const MachineModule& module, ByteBuffer& out, Sections& sections,
                          std::size_t textOffset) {
    ByteBuffer strings;
    strings.u8(0);
    std::set<std::string> libraries;
    std::map<std::string, std::string> symbolOwners;
    std::vector<std::uint32_t> needed;
    std::map<std::string, std::size_t> slots;
    std::vector<std::uint32_t> symbols;
    for (const auto& key : module.imports) {
        const auto sep = key.find('!');
        if (sep == std::string::npos || sep == 0 || sep + 1 == key.size() ||
            key.find('!', sep + 1) != std::string::npos || key.find('\0') != std::string::npos) {
            throw std::runtime_error("invalid ELF import: " + key);
        }
        const auto library = key.substr(0, sep);
        const auto name = key.substr(sep + 1);
        const auto owner = symbolOwners.emplace(name, library);
        if (!owner.second && owner.first->second != library) {
            throw std::runtime_error("conflicting ELF imports for symbol: " + name);
        }
        if (!slots.emplace(key, symbols.size()).second) continue;
        if (libraries.insert(library).second) needed.push_back(appendString(strings, library));
        symbols.push_back(appendString(strings, name));
    }
    const auto runPath = appendString(strings, kRunPath);

    DynamicLayout layout;
    layout.interpreter = appendString(out, kInterpreter);
    sections.add(".interp", 1, 2, layout.interpreter, kInterpreter.size() + 1, 1);
    const auto strtab = out.size();
    out.append(strings.data());
    const auto strIndex = sections.add(".dynstr", 3, 2, strtab, strings.size(), 1);

    out.zeroes(alignUp(out.size(), 8) - out.size());
    const auto symtab = out.size();
    out.zeroes(24);
    for (auto name : symbols) {
        out.u32(name);
        out.u8(0x12);
        out.zeroes(19);
    }
    const auto symIndex = sections.add(".dynsym", 11, 2, symtab, out.size() - symtab, 8, 24, strIndex, 1);

    const auto hash = out.size();
    out.u32(1);
    out.u32(static_cast<std::uint32_t>(symbols.size() + 1));
    out.u32(1);
    out.u32(0);
    for (std::size_t i = 1; i <= symbols.size(); ++i) {
        out.u32(i == symbols.size() ? 0 : static_cast<std::uint32_t>(i + 1));
    }
    sections.add(".hash", 5, 2, hash, out.size() - hash, 4, 4, symIndex);

    out.zeroes(alignUp(out.size(), 8) - out.size());
    const auto rela = out.size();
    const auto relaSize = symbols.size() * 24;
    layout.readEnd = rela + relaSize;
    layout.writable = alignUp(layout.readEnd, kPageSize);
    for (std::size_t i = 0; i < symbols.size(); ++i) {
        out.u64(kBaseAddress + layout.writable + i * 8);
        out.u64((static_cast<std::uint64_t>(i + 1) << 32) | 6);
        out.u64(0);
    }
    sections.add(".rela.dyn", 4, 2, rela, relaSize, 8, 24, symIndex);
    out.zeroes(layout.writable - out.size());
    out.zeroes(symbols.size() * 8);
    sections.add(".got", 1, 3, layout.writable, symbols.size() * 8, 8, 8);
    for (const auto& fixup : module.iatFixups) {
        const auto slot = slots.find(fixup.symbol);
        if (slot == slots.end()) throw std::runtime_error("unknown ELF import: " + fixup.symbol);
        if (fixup.dispOffset > module.text.size() || module.text.size() - fixup.dispOffset < 4) {
            throw std::runtime_error("ELF import fixup outside text");
        }
        const auto offset = textOffset + fixup.dispOffset;
        const auto disp = layout.writable + slot->second * 8 - (offset + 4);
        if (disp > std::numeric_limits<std::int32_t>::max()) {
            throw std::runtime_error("ELF import displacement out of range");
        }
        out.patch_u32(offset, static_cast<std::uint32_t>(disp));
    }

    layout.dynamic = out.size();
    auto tag = [&](std::uint64_t type, std::uint64_t value) {
        out.u64(type);
        out.u64(value);
    };
    for (auto library : needed) tag(1, library);
    tag(29, runPath);
    tag(4, kBaseAddress + hash);
    tag(5, kBaseAddress + strtab);
    tag(6, kBaseAddress + symtab);
    tag(10, strings.size());
    tag(11, 24);
    tag(7, kBaseAddress + rela);
    tag(8, relaSize);
    tag(9, 24);
    tag(0, 0);
    layout.dynamicSize = out.size() - layout.dynamic;
    sections.add(".dynamic", 6, 3, layout.dynamic, layout.dynamicSize, 8, 16, strIndex);
    return layout;
}

struct SharedLayout {
    std::size_t writable = 0;
    std::size_t dynamic = 0;
    std::size_t dynamicSize = 0;
    std::size_t loadEnd = 0;
};

SharedLayout emitSharedTables(const MachineModule& module, ByteBuffer& out, Sections& sections,
                              std::size_t textOffset, std::uint16_t textSection) {
    if (module.imports.empty() && !module.iatFixups.empty()) {
        throw std::runtime_error("ELF IAT fixups require non-empty imports");
    }
    ByteBuffer strings;
    strings.u8(0);
    std::map<std::string, std::uint32_t> exportOffsets;
    for (const auto& exp : module.exports) {
        if (exp.name.empty() || exp.name.find('\0') != std::string::npos) {
            throw std::runtime_error("invalid ELF export name");
        }
        if (!exportOffsets.emplace(exp.name, exp.offset).second) {
            throw std::runtime_error("duplicate ELF export: " + exp.name);
        }
    }
    if (exportOffsets.empty()) {
        throw std::runtime_error("ELF shared library requires at least one export");
    }
    struct ImportEntry {
        std::string key;
        std::uint32_t nameOffset = 0;
        std::uint32_t symbolIndex = 0;
    };
    std::map<std::string, std::string> importOwners;
    std::vector<ImportEntry> imports;
    std::map<std::string, std::size_t> importSlots;
    std::map<std::string, std::uint32_t> libraries;
    std::vector<std::string> libraryOrder;
    for (const auto& key : module.imports) {
        const auto sep = key.find('!');
        if (sep == std::string::npos || sep == 0 || sep + 1 == key.size() ||
            key.find('!', sep + 1) != std::string::npos || key.find('\0') != std::string::npos) {
            throw std::runtime_error("invalid ELF import: " + key);
        }
        const auto library = key.substr(0, sep);
        const auto name = key.substr(sep + 1);
        const auto owner = importOwners.emplace(name, library);
        if (!owner.second && owner.first->second != library) {
            throw std::runtime_error("conflicting ELF imports for symbol: " + name);
        }
        if (importSlots.count(key) != 0) continue;
        if (!libraries.count(library)) {
            libraries[library] = 0;
            libraryOrder.push_back(library);
        }
        const std::size_t slot = imports.size();
        importSlots[key] = slot;
        ImportEntry entry;
        entry.key = key;
        imports.push_back(entry);
    }
    for (const auto& library : libraryOrder) {
        libraries[library] = appendString(strings, library);
    }
    std::vector<std::uint32_t> exportNameOffsets;
    for (const auto& entry : exportOffsets) {
        exportNameOffsets.push_back(appendString(strings, entry.first));
    }
    for (std::size_t i = 0; i < imports.size(); ++i) {
        auto& entry = imports[i];
        entry.nameOffset = appendString(strings, entry.key.substr(entry.key.find('!') + 1));
        entry.symbolIndex = static_cast<std::uint32_t>(1 + exportNameOffsets.size() + i);
    }
    const std::size_t strtab = out.size();
    out.append(strings.data());
    const auto strIndex = sections.add(".dynstr", 3, 2, strtab, strings.size(), 1);

    out.zeroes(alignUp(out.size(), 8) - out.size());
    const std::size_t symtab = out.size();
    out.zeroes(24);
    std::size_t index = 0;
    for (const auto& [name, offset] : exportOffsets) {
        out.u32(exportNameOffsets[index]);
        out.u8(0x12);
        out.u8(0);
        out.u16(textSection);
        out.u64(textOffset + offset);
        out.u64(0);
        index += 1;
    }
    for (const auto& entry : imports) {
        out.u32(entry.nameOffset);
        out.u8(0x12);
        out.zeroes(19);
    }
    const std::size_t totalSymbols = 1 + exportNameOffsets.size() + imports.size();
    const auto symIndex = sections.add(".dynsym", 11, 2, symtab, out.size() - symtab, 8, 24, strIndex, 1);

    const std::size_t hash = out.size();
    out.u32(1);
    out.u32(static_cast<std::uint32_t>(totalSymbols));
    out.u32(totalSymbols > 1 ? 1 : 0);
    out.u32(0);
    for (std::size_t i = 1; i < totalSymbols; ++i) {
        out.u32(i + 1 == totalSymbols ? 0 : static_cast<std::uint32_t>(i + 1));
    }
    sections.add(".hash", 5, 2, hash, out.size() - hash, 4, 4, symIndex);

    const std::size_t rela = alignUp(out.size(), 8);
    const std::size_t relaSize = imports.size() * 24;
    const std::size_t afterRela = rela + relaSize;
    const std::size_t writable = alignUp(afterRela, kPageSize);
    out.zeroes(rela - out.size());
    if (!imports.empty()) {
        for (const auto& entry : imports) {
            const std::size_t slot = importSlots.at(entry.key);
            out.u64(writable + slot * 8);
            out.u64((static_cast<std::uint64_t>(entry.symbolIndex) << 32) | 6);
            out.u64(0);
        }
        sections.add(".rela.dyn", 4, 2, rela, relaSize, 8, 24, symIndex);
    }
    out.zeroes(writable - out.size());
    if (!imports.empty()) {
        const std::size_t gotSize = imports.size() * 8;
        out.zeroes(gotSize);
        sections.add(".got", 1, 3, writable, gotSize, 8, 8);
        for (const auto& fixup : module.iatFixups) {
            const auto slot = importSlots.find(fixup.symbol);
            if (slot == importSlots.end()) throw std::runtime_error("unknown ELF import: " + fixup.symbol);
            if (fixup.dispOffset > module.text.size() || module.text.size() - fixup.dispOffset < 4) {
                throw std::runtime_error("ELF import fixup outside text");
            }
            const std::size_t offset = textOffset + fixup.dispOffset;
            const std::size_t disp = writable + slot->second * 8 - (offset + 4);
            if (disp > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())) {
                throw std::runtime_error("ELF import displacement out of range");
            }
            out.patch_u32(offset, static_cast<std::uint32_t>(disp));
        }
    }
    const std::size_t dynamic = out.size();
    auto tag = [&](std::uint64_t type, std::uint64_t value) {
        out.u64(type);
        out.u64(value);
    };
    for (const auto& library : libraryOrder) tag(1, libraries[library]);
    tag(4, hash);
    tag(5, strtab);
    tag(6, symtab);
    tag(10, strings.size());
    tag(11, 24);
    if (!imports.empty()) {
        tag(7, rela);
        tag(8, relaSize);
        tag(9, 24);
    }
    tag(0, 0);
    const std::size_t dynamicSize = out.size() - dynamic;
    sections.add(".dynamic", 6, 3, dynamic, dynamicSize, 8, 16, strIndex);
    std::size_t dataOffset = 0;
    if (!module.data.empty()) {
        out.zeroes(alignUp(out.size(), 8) - out.size());
        dataOffset = out.size();
        out.append(module.data);
        sections.add(".data", 1, 3, dataOffset, module.data.size(), 8);
    }
    for (const auto& fixup : module.dataFixups) {
        if (fixup.dispOffset > module.text.size() || module.text.size() - fixup.dispOffset < 4) {
            throw std::runtime_error("ELF data fixup displacement offset out of range");
        }
        if (fixup.dataOffset >= module.data.size()) {
            throw std::runtime_error("ELF data fixup target out of range");
        }
        const std::int64_t delta = static_cast<std::int64_t>(dataOffset + fixup.dataOffset) -
                                   static_cast<std::int64_t>(textOffset + fixup.dispOffset + 4);
        if (delta < std::numeric_limits<std::int32_t>::min() ||
            delta > std::numeric_limits<std::int32_t>::max()) {
            throw std::runtime_error("ELF data fixup displacement out of range");
        }
        out.patch_u32(textOffset + fixup.dispOffset, static_cast<std::uint32_t>(static_cast<std::int32_t>(delta)));
    }
    SharedLayout layout;
    layout.writable = writable;
    layout.dynamic = dynamic;
    layout.dynamicSize = dynamicSize;
    layout.loadEnd = out.size();
    return layout;
}

std::vector<std::uint8_t> emitSharedElf(const MachineModule& module) {
    constexpr std::uint16_t kProgramCount = 4;
    const auto programSize = kProgramCount * kProgramHeaderSize;
    const auto textOffset = alignUp(kHeaderSize + programSize, kTextAlign);
    ByteBuffer out;
    out.zeroes(textOffset);
    out.append(module.text);
    Sections sections(0);
    const auto textSection = sections.add(".text", 1, 6, textOffset, module.text.size(), kTextAlign);
    const SharedLayout layout = emitSharedTables(module, out, sections, textOffset,
                                                 static_cast<std::uint16_t>(textSection));
    const auto namesIndex = sections.add(".shstrtab", 3, 0, out.size(),
                                         sections.names.size() + sizeof(".shstrtab"), 1);
    out.append(sections.names.data());
    out.zeroes(alignUp(out.size(), 8) - out.size());
    const auto sectionOffset = out.size();
    out.append(sections.headers.data());

    ByteBuffer header;
    header.u8(0x7F);
    header.u8('E');
    header.u8('L');
    header.u8('F');
    header.u8(2);
    header.u8(1);
    header.u8(1);
    header.zeroes(9);
    header.u16(3);
    header.u16(62);
    header.u32(1);
    header.u64(0);
    header.u64(kHeaderSize);
    header.u64(sectionOffset);
    header.u32(0);
    header.u16(kHeaderSize);
    header.u16(kProgramHeaderSize);
    header.u16(kProgramCount);
    header.u16(kSectionHeaderSize);
    header.u16(static_cast<std::uint16_t>(namesIndex + 1));
    header.u16(static_cast<std::uint16_t>(namesIndex));

    auto segment = [&](std::uint32_t type, std::uint32_t flags, std::size_t offset,
                       std::size_t size, std::size_t alignment) {
        const auto address = static_cast<std::uint64_t>(offset);
        header.u32(type);
        header.u32(flags);
        header.u64(offset);
        header.u64(address);
        header.u64(address);
        header.u64(size);
        header.u64(size);
        header.u64(alignment);
    };
    segment(1, 5, 0, layout.writable, kPageSize);
    segment(1, 6, layout.writable, layout.loadEnd - layout.writable, kPageSize);
    segment(2, 6, layout.dynamic, layout.dynamicSize, 8);
    segment(0x6474E551u, 6, 0, 0, 16);
    std::copy(header.data().begin(), header.data().end(), out.data().begin());
    return std::move(out.data());
}

}

std::vector<std::uint8_t> emit_elf(const MachineModule& module) {
    if (module.shared) {
        return emitSharedElf(module);
    }
    const bool dynamic = !module.imports.empty();
    if (!dynamic && !module.iatFixups.empty()) {
        throw std::runtime_error("ELF output does not support IAT fixups");
    }

    const bool hasData = !module.data.empty();
    const std::uint16_t programCount = static_cast<std::uint16_t>((dynamic ? 6 : 2) +
                                                                  (!dynamic && hasData ? 1 : 0));
    const auto programSize = programCount * kProgramHeaderSize;
    const auto textOffset = alignUp(kHeaderSize + programSize, kTextAlign);
    ByteBuffer out;
    out.zeroes(textOffset);
    out.append(module.text);
    Sections sections;
    sections.add(".text", 1, 6, textOffset, module.text.size(), kTextAlign);
    DynamicLayout layout;
    if (dynamic) {
        layout = emitImports(module, out, sections, textOffset);
    } else {
        layout.readEnd = out.size();
    }
    const bool zeroData = hasData && !dynamic &&
        std::all_of(module.data.begin(), module.data.end(),
                    [](std::uint8_t byte) { return byte == 0; });
    std::size_t dataOffset = 0;
    if (hasData) {
        if (zeroData) {
            dataOffset = alignUp(out.size(), kPageSize);
            sections.add(".bss", 8, 3, dataOffset, module.data.size(), 8);
        } else {
            if (dynamic) {
                out.zeroes(alignUp(out.size(), 8) - out.size());
            } else {
                out.zeroes(alignUp(out.size(), kPageSize) - out.size());
            }
            dataOffset = out.size();
            out.append(module.data);
            sections.add(".data", 1, 3, dataOffset, module.data.size(), 8);
        }
    }
    for (const auto& fixup : module.dataFixups) {
        if (fixup.dispOffset > module.text.size() || module.text.size() - fixup.dispOffset < 4) {
            throw std::runtime_error("ELF data fixup displacement offset out of range");
        }
        if (fixup.dataOffset >= module.data.size()) {
            throw std::runtime_error("ELF data fixup target out of range");
        }
        const std::int64_t delta = static_cast<std::int64_t>(dataOffset + fixup.dataOffset) -
                                   static_cast<std::int64_t>(textOffset + fixup.dispOffset + 4);
        if (delta < std::numeric_limits<std::int32_t>::min() ||
            delta > std::numeric_limits<std::int32_t>::max()) {
            throw std::runtime_error("ELF data fixup displacement out of range");
        }
        out.patch_u32(textOffset + fixup.dispOffset, static_cast<std::uint32_t>(static_cast<std::int32_t>(delta)));
    }
    const auto loadEnd = out.size();
    const auto namesIndex = sections.add(".shstrtab", 3, 0, out.size(),
                                         sections.names.size() + sizeof(".shstrtab"), 1);
    out.append(sections.names.data());
    out.zeroes(alignUp(out.size(), 8) - out.size());
    const auto sectionOffset = out.size();
    out.append(sections.headers.data());

    ByteBuffer header;
    header.u8(0x7F);
    header.u8('E');
    header.u8('L');
    header.u8('F');
    header.u8(2);
    header.u8(1);
    header.u8(1);
    header.zeroes(9);
    header.u16(2);
    header.u16(62);
    header.u32(1);
    header.u64(kBaseAddress + textOffset + module.entryOffset);
    header.u64(kHeaderSize);
    header.u64(sectionOffset);
    header.u32(0);
    header.u16(kHeaderSize);
    header.u16(kProgramHeaderSize);
    header.u16(programCount);
    header.u16(kSectionHeaderSize);
    header.u16(static_cast<std::uint16_t>(namesIndex + 1));
    header.u16(static_cast<std::uint16_t>(namesIndex));

    auto segment = [&](std::uint32_t type, std::uint32_t flags, std::size_t offset,
                       std::size_t size, std::size_t alignment) {
        const auto address = size ? kBaseAddress + offset : 0;
        header.u32(type);
        header.u32(flags);
        header.u64(offset);
        header.u64(address);
        header.u64(address);
        header.u64(size);
        header.u64(size);
        header.u64(alignment);
    };
    if (dynamic) {
        segment(6, 4, kHeaderSize, programSize, 8);
        segment(3, 4, layout.interpreter, kInterpreter.size() + 1, 1);
    }
    segment(1, 5, 0, layout.readEnd, kPageSize);
    if (dynamic) {
        segment(1, 6, layout.writable, loadEnd - layout.writable, kPageSize);
        segment(2, 6, layout.dynamic, layout.dynamicSize, 8);
    } else if (hasData) {
        if (zeroData) {
            const auto address = kBaseAddress + dataOffset;
            header.u32(1);
            header.u32(6);
            header.u64(0);
            header.u64(address);
            header.u64(address);
            header.u64(0);
            header.u64(module.data.size());
            header.u64(kPageSize);
        } else {
            segment(1, 6, dataOffset, module.data.size(), kPageSize);
        }
    }
    segment(0x6474E551u, 6, 0, 0, 16);
    std::copy(header.data().begin(), header.data().end(), out.data().begin());
    return std::move(out.data());
}

}
