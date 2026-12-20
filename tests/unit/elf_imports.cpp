#include "binary/elf_emitter.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

bool containsBytes(const std::vector<std::uint8_t>& bytes, std::string_view needle) {
    return std::search(bytes.begin(), bytes.end(), needle.begin(), needle.end()) != bytes.end();
}

void reject(const nife::MachineModule& module) {
    try {
        nife::emit_elf(module);
    } catch (const std::runtime_error&) {
        return;
    }
    throw std::runtime_error("invalid ELF import accepted");
}

void testImports() {
    nife::MachineModule module;
    module.imports = {"libc.so.6!getpid", "libm.so.6!cos", "libc.so.6!getuid", "libc.so.6!getpid"};
    module.text.resize(4096, 0x90);
    for (auto index : {2, 0, 1, 0}) {
        module.text.insert(module.text.end(), {0xff, 0x15, 0, 0, 0, 0});
        module.iatFixups.push_back({static_cast<std::uint32_t>(module.text.size() - 4), module.imports[index]});
    }
    const auto elf = nife::emit_elf(module);
    check(elf == nife::emit_elf(module), "nondeterministic ELF");
    auto read = [&](std::size_t offset, std::size_t width = 8) {
        std::uint64_t value = 0;
        while (width) value = value * 256 + elf.at(offset + --width);
        return value;
    };
    auto stringAt = [&](std::size_t offset) {
        std::string result;
        while (elf.at(offset)) result += static_cast<char>(elf.at(offset++));
        return result;
    };
    constexpr std::size_t base = 0x400000;
    check(read(16, 2) == 2 && read(18, 2) == 62, "expected x86-64 ET_EXEC");
    std::size_t rxEnd = 0, rwStart = 0, rwEnd = 0, dynamic = 0;
    bool stack = false, interpreter = false;
    for (std::size_t i = 0; i < read(56, 2); ++i) {
        const auto ph = read(32) + i * read(54, 2);
        const auto type = read(ph, 4), flags = read(ph + 4, 4);
        const auto offset = read(ph + 8), end = offset + read(ph + 32);
        if (type == 1) {
            check(flags == 5 || flags == 6, "unsafe load permissions");
            check(read(ph + 16) == base + offset, "incorrect load address");
            if (flags == 5) rxEnd = end;
            else {
                rwStart = offset;
                rwEnd = end;
            }
        }
        if (type == 2) dynamic = offset;
        if (type == 3) interpreter = stringAt(offset) == "/lib64/ld-linux-x86-64.so.2";
        if (type == 0x6474E551u) stack = flags == 6;
    }
    check(stack && interpreter, "missing interpreter or non-executable stack");
    check(rxEnd && rxEnd <= rwStart && rwStart % 4096 == 0, "load segments overlap");
    check(dynamic >= rwStart && dynamic < rwEnd, "dynamic table not writable");
    std::map<std::uint64_t, std::uint64_t> tags;
    std::vector<std::uint64_t> needed;
    for (auto pos = dynamic; read(pos); pos += 16) {
        const auto tag = read(pos), value = read(pos + 8);
        if (tag == 1) needed.push_back(value);
        else tags[tag] = value;
    }
    const auto strings = tags.at(5) - base;
    check(needed.size() == 2 && stringAt(strings + needed[0]) == "libc.so.6" &&
          stringAt(strings + needed[1]) == "libm.so.6", "incorrect DT_NEEDED list");
    check(tags.count(29) == 1 && tags.count(15) == 0 &&
          stringAt(strings + tags.at(29)) == "$ORIGIN", "expected DT_RUNPATH $ORIGIN only");
    check(tags.at(8) == 72 && tags.at(9) == 24 && tags.at(11) == 24, "incorrect table sizes");
    std::map<std::size_t, std::string> got;
    const auto relocs = tags.at(7) - base;
    for (auto pos = relocs; pos < relocs + tags.at(8); pos += 24) {
        const auto slot = read(pos) - base;
        check(slot >= rwStart && slot + 8 <= dynamic && read(slot) == 0, "invalid GOT slot");
        check(read(pos + 8, 4) == 6 && read(pos + 16) == 0, "expected eager GLOB_DAT");
        const auto symbol = tags.at(6) - base + read(pos + 12, 4) * 24;
        check(read(symbol + 4, 4) == 0x12, "expected global undefined function");
        got[slot] = stringAt(strings + read(symbol, 4));
    }
    for (const auto& fixup : module.iatFixups) {
        const auto disp = read(24) - base + fixup.dispOffset;
        check(got.at(disp + 4 + read(disp, 4)) == fixup.symbol.substr(fixup.symbol.find('!') + 1),
              "call targets wrong GOT slot");
    }
    module.iatFixups[0].dispOffset = static_cast<std::uint32_t>(module.text.size() - 3);
    reject(module);
    module.iatFixups = {{2, "libc.so.6!missing"}};
    reject(module);
    module.iatFixups.clear();
    for (const auto* key : {"ExitProcess", "!getpid", "libc.so.6!", "libc.so.6!!getpid"}) {
        module.imports = {key};
        reject(module);
    }
    module.imports = {"liba.so!Value", "libb.so!Value"};
    reject(module);
    module.imports = {"liba.so!Value"};
}

void testRunPathIsolation() {
    nife::MachineModule plain;
    plain.text.resize(64, 0x90);
    const auto staticElf = nife::emit_elf(plain);
    check(staticElf == nife::emit_elf(plain), "static ELF nondeterministic");
    check(staticElf.at(16) == 2 && staticElf.at(17) == 0, "static ELF must remain ET_EXEC");
    check(staticElf.at(56) == 2 && staticElf.at(57) == 0, "static ELF must keep two program headers");
    check(!containsBytes(staticElf, "$ORIGIN"), "static ELF must not gain a runpath");

    nife::MachineModule shared;
    shared.shared = true;
    shared.text.resize(64, 0x90);
    shared.exports = {{"Value", 0}};
    const auto sharedElf = nife::emit_elf(shared);
    check(sharedElf == nife::emit_elf(shared), "shared ELF nondeterministic");
    check(sharedElf.at(16) == 3 && sharedElf.at(17) == 0, "shared ELF must remain ET_DYN");
    check(!containsBytes(sharedElf, "$ORIGIN"), "shared ELF must not gain a runpath");
}

}

int main() {
    try {
        testImports();
        testRunPathIsolation();
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
