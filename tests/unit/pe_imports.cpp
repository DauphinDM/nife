#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>

#include "binary/pe_emitter.h"

namespace {

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void expectRejected(const nife::MachineModule& module) {
    try {
        nife::emit_pe(module);
    } catch (const std::runtime_error&) {
        return;
    }
    throw std::runtime_error("Invalid PE import or fixup accepted");
}

}

int main() {
    nife::MachineModule module;
    module.text.resize(0x1001);
    module.imports = {"ExitProcess", "SDL2.dll!SDL_Init", "kernel32.dll!WriteFile",
                      "SDL2.dll!WriteFile", "SDL2.dll!SDL_Quit"};
    for (const auto& key : module.imports) {
        module.iatFixups.push_back({static_cast<std::uint32_t>(module.iatFixups.size() * 4), key});
    }
    const auto pe = nife::emit_pe(module);
    auto u32 = [&](std::uint32_t offset) {
        std::uint32_t result = 0;
        for (unsigned i = 0; i < 4; ++i) {
            result |= static_cast<std::uint32_t>(pe.at(offset + i)) << (8 * i);
        }
        return result;
    };
    const auto idata = u32(0x1B0 + 20);
    const auto base = u32(0x1B0 + 12);
    auto raw = [&](std::uint32_t rva) { return idata + (rva - base); };
    auto name = [&](std::uint32_t rva) {
        std::string result;
        for (auto i = raw(rva); pe.at(i); ++i) result += static_cast<char>(pe.at(i));
        return result;
    };
    check(base == 0x3000 && u32(0x110) == base && u32(0x114) == 60, "Import directory");
    const auto iat = u32(0x168);
    check(iat % 8 == 0 && u32(0x16C) == 56, "IAT directory");
    std::map<std::string, std::uint32_t> slots;
    auto slot = iat;
    for (auto descriptor = idata; descriptor < idata + 40; descriptor += 20) {
        const auto dll = name(u32(descriptor + 12));
        auto lookup = u32(descriptor);
        check(lookup % 8 == 0 && u32(descriptor + 16) == slot, "Thunk addresses");
        for (;;) {
            const auto hint = u32(raw(lookup));
            const auto rawSlot = raw(slot);
            const auto rawLookup = raw(lookup);
            check(hint == u32(rawSlot) && !u32(rawSlot + 4) && !u32(rawLookup + 4),
                  "ILT and IAT entries");
            lookup += 8;
            slot += 8;
            if (!hint) break;
            check(hint % 2 == 0 && (u32(raw(hint)) & 0xFFFF) == 0, "Import hint");
            slots.emplace(dll + "!" + name(hint + 2), slot - 8);
        }
    }
    check(slot == iat + 56 && slots.size() == module.imports.size(), "Thunk count");
    for (unsigned i = 40; i < 60; ++i) check(!pe.at(idata + i), "Null descriptor");
    for (const auto& fixup : module.iatFixups) {
        const auto key = fixup.symbol == "ExitProcess" ? "kernel32.dll!ExitProcess" : fixup.symbol;
        const auto next = 0x1000 + fixup.dispOffset + 4;
        check(next + u32(0x200 + fixup.dispOffset) == slots.at(key), "Wrong IAT target");
    }

    module.iatFixups = {{0, "WriteFile"}};
    expectRejected(module);
    module.iatFixups = {{0, "shell32.dll!WriteFile"}};
    expectRejected(module);
    module.iatFixups = {{0x1000, "SDL2.dll!SDL_Init"}};
    expectRejected(module);
    module.iatFixups.clear();
    for (const auto* key : {"", "!name", "dll!", "dll!a!b"}) {
        module.imports = {key};
        expectRejected(module);
    }
}
