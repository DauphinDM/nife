#include "driver/driver.h"

#include "binary/elf_emitter.h"
#include "binary/pe_emitter.h"
#include "codegen/codegen.h"
#include "codegen/target.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "frontend/sema.h"
#include "support/diagnostics.h"

#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#ifndef NIFE_VERSION
#define NIFE_VERSION "0.0.0"
#endif

namespace nife {

namespace {

namespace fs = std::filesystem;

struct Options {
    std::optional<Target> target;
    std::string output;
    std::vector<std::string> inputs;
    std::vector<std::string> libraries;
    fs::path libraryDir;
    bool listLibraries = false;
    bool shared = false;
    bool help = false;
    bool version = false;
};

void printUsage(std::ostream& out) {
    out << "usage: nifec --target <linux-x64|windows-x64> -o <output> [--shared] "
           "[--lib-dir DIR] [--lib Name ...] <input.nife> [other.nife ...]\n"
           "       nifec --list-libs [--lib-dir DIR]\n";
}

bool validLibraryName(const std::string& name) {
    Diagnostics diags;
    const auto tokens = Lexer(name, diags).lex();
    return !diags.hasErrors() && tokens.size() == 2 && tokens.front().kind == TokenKind::Identifier &&
           tokens.front().text == name;
}

bool parseOptions(int argc, char** argv, Options& opts, std::string& error) {
    const auto applyTarget = [&](const std::string& val) {
        if (val == "linux-x64") opts.target = Target::LinuxX64;
        else if (val == "windows-x64") opts.target = Target::WindowsX64;
        else {
            error = "unknown target '" + val + "' (expected linux-x64 or windows-x64)";
            return false;
        }
        return true;
    };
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
        if (arg == "--list-libs") {
            opts.listLibraries = true;
            continue;
        }
        if (arg == "--lib" || arg == "--lib-dir") {
            if (i + 1 >= argc || !argv[i + 1][0] || argv[i + 1][0] == '-') {
                error = "missing value after " + arg;
                return false;
            }
            const std::string value = argv[++i];
            if (arg == "--lib-dir") {
                opts.libraryDir = value;
            } else if (validLibraryName(value)) {
                opts.libraries.push_back(value);
            } else {
                error = "invalid library name '" + value + "'";
                return false;
            }
            continue;
        }
        if (arg == "--target") {
            if (i + 1 >= argc) {
                error = "missing value after --target";
                return false;
            }
            if (!applyTarget(argv[++i])) return false;
            continue;
        }
        if (arg.rfind("--target=", 0) == 0) {
            if (!applyTarget(arg.substr(9))) return false;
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
    if (opts.listLibraries) {
        if (opts.target || opts.shared || !opts.output.empty() || !opts.inputs.empty() || !opts.libraries.empty()) {
            error = "--list-libs only accepts --lib-dir";
            return false;
        }
        return true;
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
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (!ec) data.reserve(static_cast<std::size_t>(size));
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

fs::path executableDir(const fs::path& command) {
    constexpr bool windows = fs::path::preferred_separator == '\\';
    const auto locate = [](fs::path path) -> fs::path {
        if (windows && !path.has_extension()) path += ".exe";
        std::error_code ec;
        const auto status = fs::status(path, ec);
        if (!fs::is_regular_file(status)) return {};
        constexpr auto executable = fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec;
        if (!windows && (status.permissions() & executable) == fs::perms::none) return {};
        const auto resolved = fs::canonical(path, ec);
        return ec ? fs::path{} : resolved.parent_path();
    };
    if (command.has_parent_path()) return locate(command);
    if (const char* path = std::getenv("PATH")) {
        std::istringstream entries(path);
        std::string entry;
        while (std::getline(entries, entry, windows ? ';' : ':')) {
            if (entry.empty()) continue;
            auto dir = locate(fs::path(entry) / command);
            if (!dir.empty()) return dir;
        }
    }
    return {};
}

fs::path libraryDir(const char* command) {
    const auto dir = executableDir(command);
    if (dir.empty()) return {};
    const fs::path libraries = "share/nife/lib";
    if (dir.filename() != "bin" || fs::is_directory(dir / libraries)) return dir / libraries;
    const auto root = dir.parent_path();
    const auto marker = root / ".default";
    if (fs::is_regular_file(marker)) {
        const auto version = readFile(marker);
        if (version == NIFE_VERSION || version == NIFE_VERSION "\n" || version == NIFE_VERSION "\r\n") {
            return root / NIFE_VERSION / libraries;
        }
    }
    return root / libraries;
}

bool parseFile(const std::string& path, std::size_t fileIndex, Program& program,
               std::set<std::string>& provided, std::vector<std::string>& libraries,
               const std::string& expected = {}) {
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
        if (!diags.hasErrors() && !expected.empty() && file.namespaceName != expected) {
            std::cerr << "nifec: library '" << path << "' must declare namespace '" << expected << "'\n";
            return false;
        }
        provided.insert(file.namespaceName);
        libraries.insert(libraries.end(), file.usings.begin(), file.usings.end());
        for (auto& def : file.structs) program.structs.push_back(std::move(def));
        for (auto& def : file.enums) program.enums.push_back(std::move(def));
        for (auto& fn : file.functions) program.functions.push_back(std::move(fn));
        const int structTemplateBase = static_cast<int>(program.structTemplates.size());
        for (auto& def : file.structTemplates) {
            for (auto& method : def->methods) {
                if (method->ownerTemplateIndex >= 0) method->ownerTemplateIndex += structTemplateBase;
            }
            program.structTemplates.push_back(std::move(def));
        }
        for (auto& def : file.enumTemplates) program.enumTemplates.push_back(std::move(def));
        for (auto& fn : file.functionTemplates) program.functionTemplates.push_back(std::move(fn));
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

    if (!opts.libraryDir.empty() && !fs::is_directory(opts.libraryDir)) {
        std::cerr << "nifec: not a library directory: '" << opts.libraryDir.string() << "'\n";
        return 1;
    }
    if (opts.listLibraries) {
        if (opts.libraryDir.empty()) opts.libraryDir = libraryDir(argv[0]);
        if (!fs::is_directory(opts.libraryDir)) return 0;
        std::set<std::string> names;
        for (const auto& entry : fs::directory_iterator(opts.libraryDir)) {
            if (entry.path().extension() != ".nife" || !entry.is_regular_file()) continue;
            const auto name = entry.path().stem().string();
            if (name != "std" && validLibraryName(name)) names.insert(name);
        }
        for (const auto& name : names) std::cout << name << '\n';
        return 0;
    }

    Program program;
    std::set<std::string> provided{"std"};
    bool parsed = true;
    for (std::size_t i = 0; i < opts.inputs.size(); ++i) {
        if (!parseFile(opts.inputs[i], i, program, provided, opts.libraries)) parsed = false;
    }
    if (!parsed) return 1;
    for (std::size_t i = 0; i < opts.libraries.size(); ++i) {
        const auto name = opts.libraries[i];
        if (provided.contains(name)) continue;
        if (!validLibraryName(name)) {
            std::cerr << "nifec: invalid library name '" << name << "'\n";
            return 1;
        }
        if (opts.libraryDir.empty()) opts.libraryDir = libraryDir(argv[0]);
        const auto path = opts.libraryDir / (name + ".nife");
        if (opts.libraryDir.empty() || !fs::is_regular_file(path)) {
            std::cerr << "nifec: library '" << name << "' not found";
            if (!opts.libraryDir.empty()) std::cerr << " in '" << opts.libraryDir.string() << "'";
            std::cerr << "; use --lib-dir DIR or supply its source file\n";
            return 1;
        }
        opts.inputs.push_back(path.string());
        if (!parseFile(opts.inputs.back(), opts.inputs.size() - 1, program, provided, opts.libraries, name)) return 1;
    }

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
