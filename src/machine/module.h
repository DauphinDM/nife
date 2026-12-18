#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace nife {

struct Symbol {
    std::string name;
    std::uint32_t offset = 0;
};

struct CallFixup {
    std::uint32_t dispOffset = 0;
    std::string target;
};

struct IatFixup {
    std::uint32_t dispOffset = 0;
    std::string symbol;
};

struct ExportSymbol {
    std::string name;
    std::uint32_t offset = 0;
};

struct MachineModule {
    std::vector<std::uint8_t> text;
    std::uint32_t entryOffset = 0;
    std::vector<Symbol> symbols;
    std::vector<CallFixup> calls;
    std::vector<IatFixup> iatFixups;
    std::vector<std::string> imports;
    std::vector<ExportSymbol> exports;
    bool shared = false;
    std::string libraryName;
};

}
