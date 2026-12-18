#include "driver/driver.h"

#include "binary/elf_emitter.h"
#include "binary/pe_emitter.h"
#include "codegen/codegen.h"
#include "codegen/target.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "frontend/sema.h"
#include "support/diagnostics.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace nife {

namespace {

struct Options {
    std::optional<Target> target;
    std::string output;
    std::string input;
    bool help = false;
};

void printUsage(std::ostream& out) {
    out << "usage: nifec --target <linux-x64|windows-x64> -o <output> <input.nife>\n";
}

bool parseOptions(int argc, char** argv, Options& opts, std::string& error) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            opts.help = true;
            return true;
        }
        if (arg == "--target") {
            if (i + 1 >= argc) {
                error = "missing value after --target";
                return false;
            }
            const std::string val = argv[++i];
            if (val == "linux-x64") opts.target = Target::LinuxX64;
            else if (val == "windows-x64") opts.target = Target::WindowsX64;
            else {
                error = "unknown target '" + val + "' (expected linux-x64 or windows-x64)";
                return false;
            }
            continue;
        }
        if (arg.rfind("--target=", 0) == 0) {
            const std::string val = arg.substr(9);
            if (val == "linux-x64") opts.target = Target::LinuxX64;
            else if (val == "windows-x64") opts.target = Target::WindowsX64;
            else {
                error = "unknown target '" + val + "' (expected linux-x64 or windows-x64)";
                return false;
            }
            continue;
        }
        if (arg == "-o") {
            if (i + 1 >= argc) {
                error = "missing value after -o";
                return false;
            }
            opts.output = argv[++i];
            continue;
        }
        if (arg.rfind("-o", 0) == 0 && arg.size() > 2) {
            opts.output = arg.substr(2);
            continue;
        }
        if (!arg.empty() && arg[0] == '-') {
            error = "unknown option '" + arg + "'";
            return false;
        }
        if (!opts.input.empty()) {
            error = "multiple input files are not supported in this compiler slice";
            return false;
        }
        opts.input = arg;
    }
    if (!opts.target) {
        error = "missing required --target";
        return false;
    }
    if (opts.input.empty()) {
        error = "missing input .nife file";
        return false;
    }
    if (opts.output.empty()) {
        error = "missing required -o <output>";
        return false;
    }
    return true;
}

std::optional<std::string> readFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (!in.good() && !in.eof()) return std::nullopt;
    return data;
}

bool writeFile(const std::filesystem::path& path, const std::vector<std::uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(out);
}

}

int runDriver(int argc, char** argv) {
    Options opts;
    std::string cliError;
    if (!parseOptions(argc, argv, opts, cliError)) {
        std::cerr << "nifec: " << cliError << "\n";
        printUsage(std::cerr);
        return 2;
    }
    if (opts.help) {
        printUsage(std::cout);
        return 0;
    }

    const std::filesystem::path inputPath(opts.input);
    const std::filesystem::path outputPath(opts.output);
    const auto source = readFile(inputPath);
    if (!source) {
        std::cerr << "nifec: cannot read source file '" << opts.input << "'\n";
        return 1;
    }

    Diagnostics diags;
    Lexer lexer(*source, diags);
    std::vector<Token> tokens = lexer.lex();
    if (diags.hasErrors()) {
        diags.print(std::cerr, opts.input);
        return 1;
    }

    Parser parser(std::move(tokens), diags);
    Program program = parser.parse();
    if (diags.hasErrors()) {
        diags.print(std::cerr, opts.input);
        return 1;
    }

    Sema sema(program, diags);
    if (!sema.analyze()) {
        diags.print(std::cerr, opts.input);
        return 1;
    }

    const Target target = *opts.target;
    Codegen codegen(program, diags, target);
    MachineModule module = codegen.generate();
    if (diags.hasErrors()) {
        diags.print(std::cerr, opts.input);
        return 1;
    }

    std::vector<std::uint8_t> image;
    try {
        if (target == Target::LinuxX64) image = emit_elf(module);
        else image = emit_pe(module);
    } catch (const std::exception& e) {
        std::cerr << "nifec: emission failed: " << e.what() << "\n";
        return 1;
    }

    if (!writeFile(outputPath, image)) {
        std::cerr << "nifec: cannot write output file '" << opts.output << "'\n";
        return 1;
    }

    if (target == Target::LinuxX64) {
        std::error_code ec;
        std::filesystem::permissions(
            outputPath,
            std::filesystem::perms::owner_exec | std::filesystem::perms::group_exec | std::filesystem::perms::others_exec,
            std::filesystem::perm_options::add, ec);
    }
    return 0;
}

}
