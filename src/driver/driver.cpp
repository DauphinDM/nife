#include "driver/driver.h"

#include "binary/elf_emitter.h"
#include "binary/pe_emitter.h"
#include "codegen/codegen.h"
#include "codegen/target.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "frontend/sema.h"
#include "support/diagnostics.h"

#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#ifndef NIFE_VERSION
#define NIFE_VERSION "0.0.0"
#endif

namespace nife {

namespace {

struct Options {
    std::optional<Target> target;
    std::string output;
    std::vector<std::string> inputs;
    bool shared = false;
    bool help = false;
    bool version = false;
};

void printUsage(std::ostream& out) {
    out << "usage: nifec --target <linux-x64|windows-x64> -o <output> [--shared] <input.nife> [other.nife ...]\n";
}

bool parseOptions(int argc, char** argv, Options& opts, std::string& error) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            opts.help = true;
            return true;
        }
        if (arg == "--version") {
            opts.version = true;
            return true;
        }
        if (arg == "--shared") {
            opts.shared = true;
            continue;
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
        opts.inputs.push_back(arg);
    }
    if (!opts.target) {
        error = "missing required --target";
        return false;
    }
    if (opts.inputs.empty()) {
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
    std::string data;
    char chunk[8192];
    while (in.read(chunk, sizeof chunk)) data.append(chunk, sizeof chunk);
    if (in.bad() || !in.eof()) return std::nullopt;
    data.append(chunk, static_cast<std::size_t>(in.gcount()));
    in.clear();
    in.close();
    if (!in) return std::nullopt;
    return data;
}

bool writeFile(const std::filesystem::path& path, const std::vector<std::uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    out.close();
    return static_cast<bool>(out);
}

bool parseFile(const std::string& path, std::size_t fileIndex, Program& program) {
    const auto source = readFile(path);
    if (!source) {
        std::cerr << "nifec: cannot read source file '" << path << "'\n";
        return false;
    }

    Diagnostics diags;
    Lexer lexer(*source, diags);
    auto tokens = lexer.lex();
    if (!diags.hasErrors()) {
        for (auto& token : tokens) token.loc.fileIndex = fileIndex;
        Parser parser(std::move(tokens), diags);
        Program file = parser.parse();
        for (auto& fn : file.functions) program.functions.push_back(std::move(fn));
    }
    diags.print(std::cerr, path);
    return !diags.hasErrors();
}

}

int runDriver(int argc, char** argv) try {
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
    if (opts.version) {
        std::cout << "nifec " << NIFE_VERSION << "\n";
        return 0;
    }

    Program program;
    bool parsed = true;
    for (std::size_t i = 0; i < opts.inputs.size(); ++i) {
        if (!parseFile(opts.inputs[i], i, program)) parsed = false;
    }
    if (!parsed) return 1;

    Diagnostics diags;
    Sema sema(program, diags, opts.shared);
    if (!sema.analyze()) {
        diags.print(std::cerr, opts.inputs);
        return 1;
    }

    const Target target = *opts.target;
    Codegen codegen(program, diags, target, opts.shared);
    MachineModule module = codegen.generate();
    if (diags.hasErrors()) {
        diags.print(std::cerr, opts.inputs);
        return 1;
    }

    const std::filesystem::path outputPath(opts.output);
    std::vector<std::uint8_t> image;
    try {
        if (opts.shared && !outputPath.empty()) {
            module.libraryName = outputPath.filename().string();
        }
        if (target == Target::LinuxX64) image = emit_elf(module);
        else image = emit_pe(module);
    } catch (const std::exception& e) {
        std::cerr << "nifec: emission failed: " << e.what() << "\n";
        return 1;
    }

    if (std::filesystem::exists(outputPath)) {
        for (const auto& input : opts.inputs) {
            if (std::filesystem::equivalent(outputPath, input)) {
                std::cerr << "nifec: output would overwrite source file '" << input << "'\n";
                return 1;
            }
        }
    }
    if (!writeFile(outputPath, image)) {
        std::cerr << "nifec: cannot write output file '" << opts.output << "'\n";
        return 1;
    }

    if (target == Target::LinuxX64 && !opts.shared) {
        std::error_code ec;
        std::filesystem::permissions(
            outputPath,
            std::filesystem::perms::owner_exec | std::filesystem::perms::group_exec | std::filesystem::perms::others_exec,
            std::filesystem::perm_options::add, ec);
    }
    return 0;
} catch (const std::exception& e) {
    std::cerr << "nifec: " << e.what() << "\n";
    return 1;
}

}
