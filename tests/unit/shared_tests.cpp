#include "binary/elf_emitter.h"
#include "binary/pe_emitter.h"
#include "machine/module.h"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const std::string& what) {
    if (!condition) {
        std::cerr << "FAIL: " << what << '\n';
        ++failures;
    }
}

std::uint64_t readLe(const std::vector<std::uint8_t>& data, std::size_t offset, std::size_t width) {
    if (offset > data.size() || width > data.size() - offset) return 0;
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

std::uint64_t readU64(const std::vector<std::uint8_t>& data, std::size_t offset) {
    return readLe(data, offset, 8);
}

std::string readCString(const std::vector<std::uint8_t>& data, std::size_t offset) {
    std::string result;
    while (offset < data.size() && data[offset] != 0) {
        result.push_back(static_cast<char>(data[offset++]));
    }
    return result;
}

bool allZero(const std::vector<std::uint8_t>& data, std::size_t offset, std::size_t count) {
    if (offset > data.size() || count > data.size() - offset) return false;
    for (std::size_t i = 0; i < count; ++i) {
        if (data[offset + i] != 0) return false;
    }
    return true;
}

bool rangeEqual(const std::vector<std::uint8_t>& data, std::size_t offset, std::string_view expected) {
    if (offset > data.size() || expected.size() > data.size() - offset) return false;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        if (data[offset + i] != static_cast<std::uint8_t>(expected[i])) return false;
    }
    return true;
}

std::vector<std::uint8_t> makeText(std::size_t size) {
    std::vector<std::uint8_t> text(size);
    for (std::size_t i = 0; i < size; ++i) {
        text[i] = static_cast<std::uint8_t>((i * 53 + 7) & 0xFF);
    }
    return text;
}

std::uint32_t alignUp(std::uint32_t value, std::uint32_t alignment) {
    return (value + alignment - 1) / alignment * alignment;
}

template<typename Fn>
void expectThrows(Fn&& fn, const std::string& what) {
    try {
        fn();
    } catch (const std::runtime_error&) {
        return;
    }
    check(false, what);
}

struct ElfSection {
    std::string name;
    std::uint32_t type = 0;
    std::uint64_t flags = 0;
    std::uint64_t address = 0;
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
    std::uint32_t link = 0;
    std::uint32_t info = 0;
    std::uint64_t align = 0;
    std::uint64_t entrySize = 0;
};

struct ElfView {
    std::vector<ElfSection> sections;
    std::map<std::string, ElfSection> byName;

    explicit ElfView(const std::vector<std::uint8_t>& elf) {
        const std::uint64_t shoff = readU64(elf, 40);
        const std::uint16_t shentsize = readU16(elf, 58);
        const std::uint16_t shnum = readU16(elf, 60);
        const std::uint16_t shstrndx = readU16(elf, 62);
        if (shentsize != 64 || shstrndx >= shnum) return;
        const std::uint64_t names = readU64(
            elf, static_cast<std::size_t>(shoff) + shstrndx * shentsize + 24);
        for (std::uint16_t i = 0; i < shnum; ++i) {
            const std::size_t base = static_cast<std::size_t>(shoff) + i * shentsize;
            ElfSection s;
            s.name = readCString(elf, static_cast<std::size_t>(names + readU32(elf, base)));
            s.type = readU32(elf, base + 4);
            s.flags = readU64(elf, base + 8);
            s.address = readU64(elf, base + 16);
            s.offset = readU64(elf, base + 24);
            s.size = readU64(elf, base + 32);
            s.link = readU32(elf, base + 40);
            s.info = readU32(elf, base + 44);
            s.align = readU64(elf, base + 48);
            s.entrySize = readU64(elf, base + 56);
            if (!s.name.empty()) byName[s.name] = s;
            sections.push_back(std::move(s));
        }
    }
};

struct DynSymbol {
    std::string name;
    std::uint64_t value = 0;
    std::uint8_t info = 0;
    std::uint16_t shndx = 0;
};

std::vector<DynSymbol> readDynSymbols(const std::vector<std::uint8_t>& elf, const ElfView& view) {
    std::vector<DynSymbol> result;
    const auto& sym = view.byName.at(".dynsym");
    const auto& str = view.byName.at(".dynstr");
    for (std::uint64_t pos = 0; pos + 24 <= sym.size; pos += 24) {
        const std::size_t entry = static_cast<std::size_t>(sym.offset + pos);
        DynSymbol s;
        s.name = readCString(elf, static_cast<std::size_t>(str.offset + readU32(elf, entry)));
        s.info = readU8(elf, entry + 4);
        s.shndx = readU16(elf, entry + 6);
        s.value = readU64(elf, entry + 8);
        result.push_back(std::move(s));
    }
    return result;
}

std::uint32_t sysvHash(std::string_view name) {
    std::uint32_t hash = 0;
    for (unsigned char c : name) {
        hash = (hash << 4) + c;
        const std::uint32_t high = hash & 0xF0000000u;
        if (high != 0) hash ^= high >> 24;
        hash &= ~high;
    }
    return hash;
}

int hashLookup(const std::vector<std::uint8_t>& elf, const ElfView& view,
               const std::vector<DynSymbol>& symbols, std::string_view name) {
    const auto& hash = view.byName.at(".hash");
    const std::uint32_t nbucket = readU32(elf, static_cast<std::size_t>(hash.offset));
    if (nbucket == 0) return -1;
    const std::size_t buckets = static_cast<std::size_t>(hash.offset + 8);
    const std::size_t chains = buckets + nbucket * 4;
    std::uint32_t index = readU32(elf, buckets + (sysvHash(name) % nbucket) * 4);
    while (index != 0 && index < symbols.size()) {
        if (symbols[index].name == name) return static_cast<int>(index);
        index = readU32(elf, chains + static_cast<std::size_t>(index) * 4);
    }
    return -1;
}

std::map<std::uint64_t, std::vector<std::uint64_t>> readDynamic(
    const std::vector<std::uint8_t>& elf, const ElfSection& dynamic) {
    std::map<std::uint64_t, std::vector<std::uint64_t>> tags;
    for (std::uint64_t pos = 0; pos + 16 <= dynamic.size; pos += 16) {
        const std::size_t at = static_cast<std::size_t>(dynamic.offset + pos);
        tags[readU64(elf, at)].push_back(readU64(elf, at + 8));
    }
    return tags;
}

void testSharedElfExports() {
    nife::MachineModule module;
    module.shared = true;
    module.text = makeText(0x180);
    module.exports = {{"Zeta", 0x120}, {"Alpha", 0x20}, {"Mid", 0x80}};
    const auto elf = nife::emit_elf(module);
    check(elf == nife::emit_elf(module), "shared ELF deterministic");
    check(elf.size() > 0x1000, "shared ELF has writable page");
    check(readU8(elf, 0) == 0x7F && readU8(elf, 1) == 'E' && readU8(elf, 2) == 'L' &&
              readU8(elf, 3) == 'F', "shared ELF magic");
    check(readU16(elf, 16) == 3, "shared ELF ET_DYN");
    check(readU16(elf, 18) == 62, "shared ELF machine");
    check(readU32(elf, 20) == 1, "shared ELF version");
    check(readU64(elf, 24) == 0, "shared ELF zero entry");
    check(readU64(elf, 32) == 64, "shared ELF phoff");
    check(readU16(elf, 52) == 64 && readU16(elf, 54) == 56 && readU16(elf, 56) == 4,
          "shared ELF phdr geometry");
    check(readU16(elf, 58) == 64 && readU16(elf, 60) == 7 && readU16(elf, 62) == 6,
          "shared ELF section geometry");

    const std::size_t ph0 = 64;
    const std::size_t ph1 = 64 + 56;
    const std::size_t ph2 = 64 + 2 * 56;
    const std::size_t ph3 = 64 + 3 * 56;
    check(readU32(elf, ph0) == 1 && readU32(elf, ph0 + 4) == 5, "shared ELF RX LOAD");
    check(readU64(elf, ph0 + 8) == 0 && readU64(elf, ph0 + 16) == 0 &&
              readU64(elf, ph0 + 24) == 0, "shared ELF RX address");
    check(readU64(elf, ph0 + 32) == 0x1000 && readU64(elf, ph0 + 40) == 0x1000 &&
              readU64(elf, ph0 + 48) == 0x1000, "shared ELF RX size/align");
    check(readU32(elf, ph1) == 1 && readU32(elf, ph1 + 4) == 6, "shared ELF RW LOAD");
    check(readU64(elf, ph1 + 8) == 0x1000 && readU64(elf, ph1 + 16) == 0x1000 &&
              readU64(elf, ph1 + 24) == 0x1000, "shared ELF RW offset");
    check(readU64(elf, ph1 + 32) == 0x60 && readU64(elf, ph1 + 40) == 0x60 &&
              readU64(elf, ph1 + 48) == 0x1000, "shared ELF RW size/align");
    check(readU32(elf, ph2) == 2 && readU32(elf, ph2 + 4) == 6, "shared ELF DYNAMIC");
    check(readU64(elf, ph2 + 8) == 0x1000 && readU64(elf, ph2 + 16) == 0x1000 &&
              readU64(elf, ph2 + 24) == 0x1000 && readU64(elf, ph2 + 32) == 0x60 &&
              readU64(elf, ph2 + 48) == 8, "shared ELF DYNAMIC address/size");
    check(readU32(elf, ph3) == 0x6474E551u && readU32(elf, ph3 + 4) == 6, "shared ELF GNU_STACK");
    check(readU64(elf, ph3 + 8) == 0 && readU64(elf, ph3 + 32) == 0 &&
              readU64(elf, ph3 + 40) == 0, "shared ELF non-exec stack");
    bool interp = false;
    for (std::size_t i = 0; i < 4; ++i) {
        const std::size_t ph = 64 + i * 56;
        if (readU32(elf, ph) == 3) interp = true;
    }
    check(!interp, "shared ELF has no PT_INTERP");

    const ElfView view(elf);
    for (const auto* name : {".text", ".dynstr", ".dynsym", ".hash", ".dynamic", ".shstrtab"}) {
        check(view.byName.count(name) == 1, std::string("shared ELF has ") + name);
    }
    check(view.byName.count(".interp") == 0, "shared ELF has no .interp");
    check(view.byName.count(".rela.dyn") == 0 && view.byName.count(".got") == 0,
          "shared ELF no relocation sections without imports");
    check(view.sections.size() == 7, "shared ELF section header count");
    const auto& text = view.byName.at(".text");
    check(text.type == 1 && text.flags == 6 && text.address == 0x120 &&
              text.offset == 0x120 && text.size == module.text.size() && text.align == 16,
          "shared ELF .text section");
    bool textMatch = true;
    for (std::size_t i = 0; i < module.text.size(); ++i) {
        if (readU8(elf, 0x120 + i) != module.text[i]) textMatch = false;
    }
    check(textMatch, "shared ELF text preserved");
    const auto& dynstr = view.byName.at(".dynstr");
    const auto& dynsym = view.byName.at(".dynsym");
    const auto& hash = view.byName.at(".hash");
    const auto& dynamic = view.byName.at(".dynamic");
    check(dynstr.type == 3 && dynstr.flags == 2, "shared ELF .dynstr");
    check(dynsym.type == 11 && dynsym.flags == 2 && dynsym.link == 2 && dynsym.info == 1 &&
              dynsym.entrySize == 24 && dynsym.size == 4 * 24, "shared ELF .dynsym");
    check(hash.type == 5 && hash.flags == 2 && hash.link == 3 && hash.size == 28 &&
              hash.align == 4, "shared ELF .hash");
    check(dynamic.type == 6 && dynamic.flags == 3 && dynamic.link == 2 &&
              dynamic.size == 6 * 16 && dynamic.align == 8 && dynamic.entrySize == 16,
          "shared ELF .dynamic");
    check(view.byName.at(".shstrtab").flags == 0 && view.byName.at(".shstrtab").address == 0,
          "shared ELF .shstrtab not allocated");

    const auto symbols = readDynSymbols(elf, view);
    check(symbols.size() == 4, "shared ELF dynsym count");
    const std::map<std::string, std::uint32_t> expected = {
        {"Alpha", 0x20}, {"Mid", 0x80}, {"Zeta", 0x120}};
    if (symbols.size() == 4) {
        check(symbols[1].name == "Alpha" && symbols[2].name == "Mid" && symbols[3].name == "Zeta",
              "shared ELF export order");
        for (std::size_t i = 1; i < symbols.size(); ++i) {
            const auto& s = symbols[i];
            check(expected.count(s.name) == 1 && s.value == 0x120 + expected.at(s.name),
                  "shared ELF export value " + s.name);
            check(s.info == 0x12 && s.shndx == 1, "shared ELF export binding " + s.name);
            check(hashLookup(elf, view, symbols, s.name) == static_cast<int>(i),
                  "shared ELF hash lookup " + s.name);
        }
        check(hashLookup(elf, view, symbols, "Missing") == -1, "shared ELF hash misses unknown");
    }

    const auto tags = readDynamic(elf, dynamic);
    check(tags.count(1) == 0, "shared ELF no DT_NEEDED");
    check(tags.at(4).at(0) == hash.offset && tags.at(5).at(0) == dynstr.offset &&
              tags.at(6).at(0) == dynsym.offset, "shared ELF dynamic pointers");
    check(tags.at(10).at(0) == dynstr.size && tags.at(11).at(0) == 24,
          "shared ELF dynamic string/symbol sizes");
    check(tags.count(7) == 0 && tags.count(8) == 0 && tags.count(9) == 0,
          "shared ELF no RELA tags without imports");

    nife::MachineModule invalid;
    invalid.shared = true;
    invalid.text = makeText(0x40);
    expectThrows([&] { (void)nife::emit_elf(invalid); }, "shared ELF rejects no exports");
    invalid.exports = {{"A", 0}, {"A", 16}};
    expectThrows([&] { (void)nife::emit_elf(invalid); }, "shared ELF rejects duplicate exports");
    invalid.exports = {{"", 0}};
    expectThrows([&] { (void)nife::emit_elf(invalid); }, "shared ELF rejects empty export name");
    invalid.exports = {{std::string("A\0B", 3), 0}};
    expectThrows([&] { (void)nife::emit_elf(invalid); }, "shared ELF rejects NUL export name");
}

void testSharedElfImports() {
    nife::MachineModule module;
    module.shared = true;
    module.text = makeText(0x180);
    module.exports = {{"Zeta", 0x120}, {"Alpha", 0x20}};
    module.imports = {"libc.so.6!abs", "libm.so.6!cos", "libc.so.6!getpid", "libc.so.6!abs"};
    module.iatFixups = {{0x10, "libc.so.6!abs"}, {0x40, "libm.so.6!cos"},
                        {0x80, "libc.so.6!getpid"}, {0x100, "libc.so.6!abs"}};
    const auto elf = nife::emit_elf(module);
    check(elf == nife::emit_elf(module), "shared ELF imports deterministic");
    const ElfView view(elf);
    check(view.sections.size() == 9, "shared ELF import section count");
    check(view.byName.count(".rela.dyn") == 1 && view.byName.count(".got") == 1,
          "shared ELF import sections");
    const auto& got = view.byName.at(".got");
    const auto& rela = view.byName.at(".rela.dyn");
    const auto& dynstr = view.byName.at(".dynstr");
    const auto& dynsym = view.byName.at(".dynsym");
    const auto& dynamic = view.byName.at(".dynamic");
    check(got.type == 1 && got.flags == 3 && got.offset == 0x1000 && got.size == 24 &&
              got.address == 0x1000 && got.align == 8 && got.entrySize == 8, "shared ELF .got");
    check(rela.type == 4 && rela.flags == 2 && rela.size == 72 && rela.entrySize == 24 &&
              rela.link == 3 && rela.align == 8 && rela.offset + rela.size <= 0x1000,
          "shared ELF .rela.dyn");
    check(allZero(elf, 0x1000, 24), "shared ELF zeroed GOT");
    check(readU64(elf, 64 + 32) == 0x1000 && readU64(elf, 64 + 40) == 0x1000,
          "shared ELF import RX load ends at page");
    const std::size_t ph1 = 64 + 56;
    check(readU64(elf, ph1 + 8) == 0x1000 && readU64(elf, ph1 + 32) == 0xc8 &&
              readU64(elf, ph1 + 40) == 0xc8, "shared ELF import RW load spans GOT and dynamic");
    check(dynamic.offset == 0x1018 && dynamic.size == 11 * 16, "shared ELF import dynamic follows GOT");

    const auto symbols = readDynSymbols(elf, view);
    check(symbols.size() == 6, "shared ELF export+import symbol count");
    check(dynsym.size == 6 * 24, "shared ELF import dynsym size");
    if (symbols.size() == 6) {
        check(symbols[0].name.empty() && symbols[0].shndx == 0, "shared ELF null symbol");
        const std::vector<std::pair<std::string, std::uint32_t>> exports = {
            {"Alpha", 0x140}, {"Zeta", 0x240}};
        for (std::size_t i = 0; i < exports.size(); ++i) {
            const auto& s = symbols[1 + i];
            check(s.name == exports[i].first && s.value == exports[i].second &&
                      s.info == 0x12 && s.shndx == 1, "shared ELF import-mode export " + s.name);
        }
        const std::vector<std::string> imports = {"abs", "cos", "getpid"};
        for (std::size_t i = 0; i < imports.size(); ++i) {
            const auto& s = symbols[3 + i];
            check(s.name == imports[i] && s.value == 0 && s.info == 0x12 && s.shndx == 0,
                  "shared ELF import symbol " + s.name);
        }
        for (std::size_t i = 1; i < symbols.size(); ++i) {
            check(hashLookup(elf, view, symbols, symbols[i].name) == static_cast<int>(i),
                  "shared ELF import-mode hash " + symbols[i].name);
        }
    }

    const std::vector<std::string> importOrder = {"abs", "cos", "getpid"};
    for (std::size_t i = 0; i < importOrder.size(); ++i) {
        const std::size_t pos = static_cast<std::size_t>(rela.offset + i * 24);
        const std::uint64_t info = readU64(elf, pos + 8);
        check(readU64(elf, pos) == 0x1000 + i * 8, "shared ELF RELA slot " + importOrder[i]);
        check((info & 0xFFFFFFFFu) == 6 && (info >> 32) == 3 + i, "shared ELF GLOB_DAT index");
        check(readU64(elf, pos + 16) == 0, "shared ELF GLOB_DAT addend");
    }

    const std::map<std::string, std::uint32_t> slotByName = {
        {"libc.so.6!abs", 0}, {"libm.so.6!cos", 1}, {"libc.so.6!getpid", 2}};
    for (const auto& fixup : module.iatFixups) {
        const std::uint32_t target = 0x1000 + slotByName.at(fixup.symbol) * 8;
        const std::uint32_t next = static_cast<std::uint32_t>(0x120 + fixup.dispOffset + 4);
        check(readU32(elf, 0x120 + fixup.dispOffset) == target - next,
              "shared ELF call fixup " + fixup.symbol);
    }

    const auto tags = readDynamic(elf, dynamic);
    check(tags.at(1).size() == 2, "shared ELF two DT_NEEDED");
    check(tags.at(1).size() == 2 &&
              readCString(elf, static_cast<std::size_t>(dynstr.offset + tags.at(1)[0])) == "libc.so.6" &&
              readCString(elf, static_cast<std::size_t>(dynstr.offset + tags.at(1)[1])) == "libm.so.6",
          "shared ELF DT_NEEDED names");
    check(tags.at(4).at(0) == view.byName.at(".hash").offset && tags.at(5).at(0) == dynstr.offset &&
              tags.at(6).at(0) == dynsym.offset, "shared ELF import dynamic pointers");
    check(tags.at(7).at(0) == rela.offset && tags.at(8).at(0) == 72 && tags.at(9).at(0) == 24,
          "shared ELF DT_RELA tags");

    nife::MachineModule bad = module;
    bad.iatFixups = {{0x200, "libc.so.6!abs"}};
    expectThrows([&] { (void)nife::emit_elf(bad); }, "shared ELF rejects missing import fixup");
    bad.iatFixups = {{0x17e, "libc.so.6!abs"}};
    expectThrows([&] { (void)nife::emit_elf(bad); }, "shared ELF rejects truncated fixup");
    bad.iatFixups = {{0x10, "libc.so.6!missing"}};
    expectThrows([&] { (void)nife::emit_elf(bad); }, "shared ELF rejects unknown import fixup");
    bad.iatFixups.clear();
    bad.imports = {"liba.so!Same", "libb.so!Same"};
    expectThrows([&] { (void)nife::emit_elf(bad); }, "shared ELF rejects conflicting imports");
    for (const std::string& key : {std::string(), std::string("libc.so!"), std::string("!abs"),
                                   std::string("libc.so!a!b"), std::string("libc.so!a\0b", 11)}) {
        bad.imports = {key};
        expectThrows([&] { (void)nife::emit_elf(bad); }, "shared ELF rejects invalid import");
    }
    bad.imports = {"libc.so!abs"};
    bad.iatFixups = {{0x10, "libc.so!other"}};
    expectThrows([&] { (void)nife::emit_elf(bad); }, "shared ELF rejects wrong import owner");
}

void checkPeSection(const std::vector<std::uint8_t>& pe, std::size_t header,
                    std::string_view name, std::uint32_t virtualSize, std::uint32_t rva,
                    std::uint32_t rawSize, std::uint32_t rawPtr, std::uint32_t characteristics) {
    std::string padded(name);
    padded.resize(8, '\0');
    check(rangeEqual(pe, header, padded), "PE section name " + std::string(name));
    check(readU32(pe, header + 8) == virtualSize, "PE section virtual size " + std::string(name));
    check(readU32(pe, header + 12) == rva, "PE section RVA " + std::string(name));
    check(readU32(pe, header + 16) == rawSize, "PE section raw size " + std::string(name));
    check(readU32(pe, header + 20) == rawPtr, "PE section raw pointer " + std::string(name));
    check(readU32(pe, header + 36) == characteristics, "PE section flags " + std::string(name));
}

void checkPeExports(const std::vector<std::uint8_t>& pe, std::uint32_t edataRva,
                    std::uint32_t edataRaw, std::string_view dllName,
                    const std::map<std::string, std::uint32_t>& expectedExports) {
    const std::size_t base = edataRaw;
    check(readU32(pe, base) == 0 && readU32(pe, base + 4) == 0 &&
              readU16(pe, base + 8) == 0 && readU16(pe, base + 10) == 0,
          "PE export directory header");
    const std::size_t count = expectedExports.size();
    const std::size_t stringsOffset = (40 + count * 10 + 3) & ~std::size_t(3);
    check(readU32(pe, base + 12) == edataRva + stringsOffset, "PE export library name RVA");
    check(readU32(pe, base + 16) == 1, "PE export ordinal base");
    check(readU32(pe, base + 20) == expectedExports.size(), "PE export function count");
    check(readU32(pe, base + 24) == expectedExports.size(), "PE export name count");
    check(readU32(pe, base + 28) == edataRva + 40, "PE export EAT RVA");
    check(readU32(pe, base + 32) == edataRva + 40 + static_cast<std::uint32_t>(count * 4),
          "PE export names RVA");
    check(readU32(pe, base + 36) ==
              edataRva + 40 + static_cast<std::uint32_t>(count * 8),
          "PE export ordinals RVA");
    const std::size_t eat = base + 40;
    const std::size_t names = eat + count * 4;
    const std::size_t ordinals = names + count * 4;
    auto rvaRaw = [&](std::uint32_t rva) { return static_cast<std::size_t>(edataRaw + rva - edataRva); };
    check(readCString(pe, rvaRaw(readU32(pe, base + 12))) == dllName, "PE export library name");
    std::size_t index = 0;
    for (const auto& [name, offset] : expectedExports) {
        const std::uint32_t nameRva = readU32(pe, names + index * 4);
        check(readCString(pe, rvaRaw(nameRva)) == name, "PE export name " + name);
        check(readU16(pe, ordinals + index * 2) == index, "PE export ordinal " + name);
        const std::uint32_t functionRva = readU32(pe, eat + index * 4);
        check(functionRva == 0x1000 + offset, "PE export RVA " + name);
        index += 1;
    }
}

void testSharedPeExports() {
    nife::MachineModule module;
    module.shared = true;
    module.text = makeText(0x180);
    module.entryOffset = 0;
    module.libraryName = "gameplay.dll";
    module.exports = {{"Zeta", 0x120}, {"Alpha", 0x20}, {"Mid", 0x80}};
    const auto pe = nife::emit_pe(module);
    check(pe == nife::emit_pe(module), "shared PE deterministic");
    check(pe.size() == 0x800, "shared PE file size");
    check(readU16(pe, 0) == 0x5A4D && readU32(pe, 0x3C) == 0x80, "shared PE DOS header");
    check(rangeEqual(pe, 0x80, std::string_view("PE\0\0", 4)), "shared PE signature");
    check(readU16(pe, 0x84) == 0x8664, "shared PE machine");
    check(readU16(pe, 0x86) == 3, "shared PE section count");
    check(readU16(pe, 0x94) == 0xF0, "shared PE optional header size");
    check(readU16(pe, 0x96) == 0x2022, "shared PE DLL characteristics");
    const std::size_t opt = 0x98;
    check(readU16(pe, opt) == 0x20B, "shared PE PE32+");
    check(readU32(pe, opt + 0x04) == 0x200, "shared PE SizeOfCode");
    check(readU32(pe, opt + 0x08) == 0x400, "shared PE SizeOfInitializedData");
    check(readU32(pe, opt + 0x10) == 0x1000, "shared PE entry point");
    check(readU32(pe, opt + 0x14) == 0x1000, "shared PE BaseOfCode");
    check(readU64(pe, opt + 0x18) == 0x140000000ULL, "shared PE ImageBase");
    check(readU32(pe, opt + 0x20) == 0x1000 && readU32(pe, opt + 0x24) == 0x200,
          "shared PE alignment");
    check(readU32(pe, opt + 0x38) == 0x4000, "shared PE SizeOfImage");
    check(readU32(pe, opt + 0x3C) == 0x200, "shared PE SizeOfHeaders");
    check(readU16(pe, opt + 0x44) == 3, "shared PE subsystem");
    check(readU16(pe, opt + 0x46) == 0x0140, "shared PE DllCharacteristics");
    check(readU32(pe, opt + 0x6C) == 16, "shared PE data directory count");
    const std::size_t dirs = opt + 0x70;
    check(readU32(pe, dirs) == 0x3000 && readU32(pe, dirs + 4) == 0x64,
          "shared PE export directory");
    check(readU32(pe, dirs + 8) == 0 && readU32(pe, dirs + 12) == 0, "shared PE no import directory");
    check(readU32(pe, dirs + 5 * 8) == 0x3064 && readU32(pe, dirs + 5 * 8 + 4) == 12,
          "shared PE relocation directory");
    for (int i = 0; i < 16; ++i) {
        if (i != 0 && i != 5) {
            check(readU32(pe, dirs + i * 8) == 0 && readU32(pe, dirs + i * 8 + 4) == 0,
                  "shared PE unused data directory");
        }
    }
    checkPeSection(pe, 0x188, ".text", 0x200, 0x1000, 0x200, 0x200, 0x60000020u);
    checkPeSection(pe, 0x1B0, ".idata", 0x200, 0x2000, 0x200, 0x400, 0xC0000040u);
    checkPeSection(pe, 0x1D8, ".edata", 0x200, 0x3000, 0x200, 0x600, 0x40000040u);
    bool textMatch = true;
    for (std::size_t i = 0; i < module.text.size(); ++i) {
        if (readU8(pe, 0x200 + i) != module.text[i]) textMatch = false;
    }
    check(textMatch, "shared PE text preserved");
    check(allZero(pe, 0x200 + module.text.size(), 0x200 - module.text.size()), "shared PE text padding");
    check(allZero(pe, 0x400, 0x200), "shared PE empty idata");
    checkPeExports(pe, 0x3000, 0x600, "gameplay.dll",
                   {{"Alpha", 0x20}, {"Mid", 0x80}, {"Zeta", 0x120}});
    check(readU32(pe, 0x664) == 0x1000 && readU32(pe, 0x668) == 12 && readU32(pe, 0x66C) == 0,
          "shared PE base relocation block");
    check(allZero(pe, 0x670, 0x800 - 0x670), "shared PE edata padding");

    nife::MachineModule invalid;
    invalid.shared = true;
    invalid.text = makeText(0x40);
    expectThrows([&] { (void)nife::emit_pe(invalid); }, "shared PE rejects no exports");
    invalid.exports = {{"A", 0}, {"A", 16}};
    expectThrows([&] { (void)nife::emit_pe(invalid); }, "shared PE rejects duplicate exports");
    invalid.exports = {{"", 0}};
    expectThrows([&] { (void)nife::emit_pe(invalid); }, "shared PE rejects empty export name");
    invalid.exports = {{std::string("A\0B", 3), 0}};
    expectThrows([&] { (void)nife::emit_pe(invalid); }, "shared PE rejects NUL export name");
    invalid.exports = {{"A", 0}};
    invalid.libraryName = std::string("bad\0.dll", 8);
    expectThrows([&] { (void)nife::emit_pe(invalid); }, "shared PE rejects NUL library name");
}

void testSharedPeImports() {
    nife::MachineModule module;
    module.shared = true;
    module.text = makeText(0x1001);
    module.libraryName = "mixed.dll";
    module.exports = {{"Stop", 0x800}, {"Run", 0x100}};
    module.imports = {"ExitProcess", "SDL2.dll!SDL_Init", "kernel32.dll!WriteFile"};
    module.iatFixups = {{0x10, "ExitProcess"}, {0x40, "kernel32.dll!WriteFile"},
                        {0x80, "SDL2.dll!SDL_Init"}};
    const auto pe = nife::emit_pe(module);
    check(pe == nife::emit_pe(module), "shared PE imports deterministic");
    const std::uint32_t textRawSize = 0x1200;
    const std::uint32_t idataRva = 0x3000;
    const std::uint32_t idataRawPtr = 0x200 + textRawSize;
    const std::uint32_t idataRawSize = readU32(pe, 0x1B0 + 16);
    const std::uint32_t idataVirtualSize = readU32(pe, 0x1B0 + 8);
    const std::uint32_t edataRva = idataRva + alignUp(idataVirtualSize, 0x1000);
    const std::uint32_t edataRawPtr = idataRawPtr + idataRawSize;
    check(readU16(pe, 0x86) == 3 && readU16(pe, 0x96) == 0x2022, "shared PE import DLL header");
    check(idataRva == 0x3000 && idataRawSize == idataVirtualSize && idataRawPtr == 0x1400,
          "shared PE import idata placement");
    check(edataRva == 0x4000 && edataRawPtr == 0x1400 + idataRawSize, "shared PE edata placement");
    const std::size_t opt = 0x98;
    const std::size_t dirs = opt + 0x70;
    check(readU32(pe, opt + 0x38) == edataRva + 0x1000, "shared PE import SizeOfImage");
    check(readU32(pe, opt + 0x08) == idataRawSize + 0x200, "shared PE import initialized data size");
    check(readU32(pe, dirs) == edataRva && readU32(pe, dirs + 4) == 0x4f,
          "shared PE export dir with imports");
    check(readU32(pe, dirs + 8) == idataRva && readU32(pe, dirs + 12) == 60, "shared PE import dir");
    const std::uint32_t iatRva = readU32(pe, dirs + 12 * 8);
    check(iatRva == idataRva + 0x68 && readU32(pe, dirs + 12 * 8 + 4) == 40, "shared PE IAT dir");
    check(readU32(pe, dirs + 5 * 8) == edataRva + 0x50 && readU32(pe, dirs + 5 * 8 + 4) == 12,
          "shared PE reloc dir with imports");
    checkPeSection(pe, 0x188, ".text", textRawSize, 0x1000, textRawSize, 0x200, 0x60000020u);
    checkPeSection(pe, 0x1B0, ".idata", idataVirtualSize, idataRva, idataRawSize, idataRawPtr,
                   0xC0000040u);
    checkPeSection(pe, 0x1D8, ".edata", 0x200, edataRva, 0x200, edataRawPtr, 0x40000040u);
    check(pe.size() == 0x200 + textRawSize + idataRawSize + 0x200, "shared PE import file size");
    checkPeExports(pe, edataRva, edataRawPtr, "mixed.dll", {{"Run", 0x100}, {"Stop", 0x800}});
    check(readU32(pe, edataRawPtr + 0x50) == 0x1000 && readU32(pe, edataRawPtr + 0x54) == 12,
          "shared PE import relocation block");

    const std::size_t idata = idataRawPtr;
    const std::uint32_t iltRva = readU32(pe, idata);
    const std::uint32_t iatDirRva = readU32(pe, idata + 16);
    check(iltRva == idataRva + 0x40 && iatDirRva == iatRva, "shared PE import descriptor");
    auto rvaRaw = [&](std::uint32_t rva) { return static_cast<std::size_t>(idataRawPtr + rva - idataRva); };
    auto lastName = [&](std::uint32_t rva) { return readCString(pe, rvaRaw(rva)); };
    check(lastName(readU32(pe, idata + 12)) == "SDL2.dll" &&
              lastName(readU32(pe, idata + 20 + 12)) == "kernel32.dll",
          "shared PE import DLL names");
    std::map<std::string, std::uint32_t> slots;
    std::size_t descriptor = idata;
    std::size_t thunk = 0;
    while (!allZero(pe, descriptor, 20)) {
        const std::string dll = lastName(readU32(pe, descriptor + 12));
        std::uint32_t lookup = readU32(pe, descriptor);
        std::uint32_t slot = readU32(pe, descriptor + 16);
        while (true) {
            const std::uint64_t entry = readU64(pe, rvaRaw(lookup));
            if (entry == 0) break;
            check(readU64(pe, rvaRaw(slot)) == entry, "shared PE ILT/IAT match");
            const std::string symbol = lastName(static_cast<std::uint32_t>(entry) + 2);
            slots.emplace(dll + "!" + symbol, slot);
            lookup += 8;
            slot += 8;
            thunk += 8;
        }
        check(readU64(pe, rvaRaw(lookup)) == 0 && readU64(pe, rvaRaw(slot)) == 0, "shared PE thunk terminators");
        descriptor += 20;
    }
    check(thunk == 24, "shared PE import thunk count");
    check(slots.size() == 3 && slots.count("kernel32.dll!ExitProcess") == 1 &&
              slots.count("kernel32.dll!WriteFile") == 1 &&
              slots.count("SDL2.dll!SDL_Init") == 1, "shared PE import symbols");
    for (const auto& fixup : module.iatFixups) {
        const std::string key = fixup.symbol == "ExitProcess" ? "kernel32.dll!ExitProcess" : fixup.symbol;
        const std::uint32_t next = 0x1000 + fixup.dispOffset + 4;
        check(readU32(pe, 0x200 + fixup.dispOffset) == slots.at(key) - next,
              "shared PE IAT fixup " + key);
    }
    check(allZero(pe, descriptor, 20), "shared PE null import descriptor");
}

}

int main() {
    try {
        testSharedElfExports();
        testSharedElfImports();
        testSharedPeExports();
        testSharedPeImports();
    } catch (const std::exception& error) {
        std::cerr << "FAIL: unexpected exception: " << error.what() << '\n';
        return 1;
    }
    if (failures != 0) {
        std::cerr << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "shared tests passed\n";
    return 0;
}
