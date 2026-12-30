#include "driver/driver.h"

#include "binary/elf_emitter.h"
#include "binary/pe_emitter.h"
#include "codegen/codegen.h"
#include "codegen/target.h"
#include "frontend/imports.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "frontend/sema.h"
#include "support/diagnostics.h"

#include <cctype>
#include <cerrno>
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

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#ifndef NIFE_VERSION
#define NIFE_VERSION "0.0.0"
#endif
#ifndef NIFE_BASE_VERSION
#define NIFE_BASE_VERSION NIFE_VERSION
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
    fs::path nativeDir;
    bool listLibraries = false;
    bool shared = false;
    bool help = false;
    bool version = false;
};

void printUsage(std::ostream& out) {
    out << "usage: nifec --target <linux-x64|windows-x64> -o <output> [--shared] "
           "[--lib-dir DIR] [--native-dir DIR] [--lib Name ...] <input.nife> [other.nife ...]\n"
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
        if (arg == "--lib" || arg == "--lib-dir" || arg == "--native-dir") {
            if (i + 1 >= argc || !argv[i + 1][0] || argv[i + 1][0] == '-') {
                error = "missing value after " + arg;
                return false;
            }
            const std::string value = argv[++i];
            if (arg == "--lib-dir") {
                opts.libraryDir = value;
            } else if (arg == "--native-dir") {
                opts.nativeDir = value;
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
        if (opts.target || opts.shared || !opts.output.empty() || !opts.inputs.empty() || !opts.libraries.empty() ||
            !opts.nativeDir.empty()) {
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

std::optional<std::string> defaultMarkerVersion(const fs::path& root) {
    if (!fs::is_regular_file(root / ".default")) return std::nullopt;
    const auto text = readFile(root / ".default");
    if (!text) return std::nullopt;
    std::size_t first = 0;
    std::size_t last = text->size();
    while (first < last && std::isspace(static_cast<unsigned char>((*text)[first]))) ++first;
    while (last > first && std::isspace(static_cast<unsigned char>((*text)[last - 1]))) --last;
    if (first == last) return std::nullopt;
    std::string version = text->substr(first, last - first);
    if (version != NIFE_VERSION && version != NIFE_BASE_VERSION && version != "nightly") {
        return std::nullopt;
    }
    return version;
}

fs::path versionedDir(const fs::path& root, const std::string& marker, const fs::path& subdir) {
    if (marker == NIFE_VERSION || marker == NIFE_BASE_VERSION) {
        const std::string candidates[] = {marker, NIFE_VERSION, NIFE_BASE_VERSION};
        for (const auto& candidate : candidates) {
            if (fs::is_directory(root / candidate / subdir)) return root / candidate / subdir;
        }
        return root / marker / subdir;
    }
    if (fs::is_directory(root / marker / subdir)) return root / marker / subdir;
    return {};
}

fs::path libraryDir(const char* command) {
    const auto dir = executableDir(command);
    if (dir.empty()) return {};
    const fs::path libraries = "share/nife/lib";
    if (dir.filename() != "bin" || fs::is_directory(dir / libraries)) return dir / libraries;
    const auto root = dir.parent_path();
    if (const auto version = defaultMarkerVersion(root)) {
        const auto resolved = versionedDir(root, *version, libraries);
        if (!resolved.empty()) return resolved;
    }
    return root / libraries;
}

fs::path nativeDir(const char* command, Target target) {
    const auto dir = executableDir(command);
    if (dir.empty()) return {};
    const fs::path natives = fs::path("share/nife/native") / (target == Target::LinuxX64 ? "linux-x64" : "windows-x64");
    if (dir.filename() != "bin" || fs::is_directory(dir / natives)) return dir / natives;
    const auto root = dir.parent_path();
    if (const auto version = defaultMarkerVersion(root)) {
        const auto resolved = versionedDir(root, *version, natives);
        if (!resolved.empty()) return resolved;
    }
    return root / natives;
}

bool validNativeLibraryName(const std::string& name) {
    if (name.empty() || name == "." || name == "..") return false;
    return name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-+_") ==
           std::string::npos;
}

fs::path resolvedPath(const fs::path& path) {
    std::error_code ec;
    auto resolved = fs::weakly_canonical(path, ec);
    if (!ec) return resolved;
    auto absolute = fs::absolute(path, ec);
    return ec ? path.lexically_normal() : absolute.lexically_normal();
}

bool samePath(const fs::path& a, const fs::path& b) {
    if (resolvedPath(a) == resolvedPath(b)) return true;
    std::error_code ec;
    return fs::exists(a, ec) && fs::exists(b, ec) && fs::equivalent(a, b, ec);
}

bool writeFileExclusive(const fs::path& path, const std::string& data, int& error) {
    error = 0;
#ifdef _WIN32
    const int fd = ::_open(path.string().c_str(), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY,
                           _S_IREAD | _S_IWRITE);
#else
    int flags = O_WRONLY | O_CREAT | O_EXCL;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    const int fd = ::open(path.c_str(), flags, 0666);
#endif
    if (fd < 0) {
        error = errno;
        return false;
    }
    std::size_t written = 0;
    bool ok = true;
    while (written < data.size()) {
        const std::size_t remaining = data.size() - written;
        const std::size_t chunk = remaining > 0x7FFFFFFF ? 0x7FFFFFFF : remaining;
#ifdef _WIN32
        const int count = ::_write(fd, data.data() + written, static_cast<unsigned>(chunk));
#else
        const auto count = ::write(fd, data.data() + written, chunk);
#endif
        if (count < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        if (count == 0) {
            ok = false;
            break;
        }
        written += static_cast<std::size_t>(count);
    }
#ifdef _WIN32
    if (::_close(fd) != 0) ok = false;
#else
    if (::close(fd) != 0) ok = false;
#endif
    if (!ok) {
        error = errno;
        std::error_code ec;
        fs::remove(path, ec);
    }
    return ok;
}

struct NativeStage {
    fs::path source;
    fs::path destination;
    std::string data;
};

bool prepareNativeStaging(const fs::path& outputPath, const std::vector<std::string>& imports,
                          const fs::path& nativeRoot, const std::vector<std::string>& inputs,
                          std::vector<NativeStage>& stages, std::string& error) {
    if (nativeRoot.empty() || imports.empty()) return true;
    const fs::path outputDir = outputPath.has_parent_path() ? outputPath.parent_path() : fs::path(".");
    std::set<std::string> seen;
    std::vector<std::string> libraries;
    for (const auto& key : imports) {
        const auto sep = key.find('!');
        if (sep == std::string::npos) continue;
        const auto library = key.substr(0, sep);
        if (!validNativeLibraryName(library)) {
            error = "invalid native library name '" + library + "'";
            return false;
        }
        if (seen.insert(library).second) libraries.push_back(library);
    }
    if (seen.contains("nifeweb.dll") || seen.contains("neatui.dll")) {
        for (const char* file : {"WebView2Loader.dll", "WebView2-LICENSE.txt"}) {
            if (seen.insert(file).second) libraries.emplace_back(file);
        }
    }
    for (const auto& library : libraries) {
        const fs::path source = nativeRoot / library;
        std::error_code ec;
        const auto status = fs::symlink_status(source, ec);
        if (ec) {
            if (ec == std::errc::no_such_file_or_directory) continue;
            error = "cannot inspect native library '" + source.string() + "'";
            return false;
        }
        if (status.type() == fs::file_type::not_found || status.type() == fs::file_type::none) continue;
        if (status.type() != fs::file_type::regular) continue;
        const auto bytes = readFile(source);
        if (!bytes) {
            error = "cannot read native library '" + source.string() + "'";
            return false;
        }
        const fs::path destination = outputDir / library;
        if (samePath(destination, outputPath)) {
            error = "native library '" + library + "' conflicts with output file '" + outputPath.string() + "'";
            return false;
        }
        for (const auto& input : inputs) {
            if (samePath(destination, input)) {
                error = "native library '" + library + "' conflicts with input file '" + input + "'";
                return false;
            }
        }
        std::error_code destEc;
        const auto destStatus = fs::symlink_status(destination, destEc);
        if (destEc && destEc != std::errc::no_such_file_or_directory) {
            error = "cannot inspect native library destination '" + destination.string() + "'";
            return false;
        }
        if (!destEc && destStatus.type() != fs::file_type::not_found &&
            destStatus.type() != fs::file_type::none) {
            if (destStatus.type() != fs::file_type::regular) {
                error = "native library destination '" + destination.string() + "' is not a regular file";
                return false;
            }
            const auto existing = readFile(destination);
            if (!existing) {
                error = "cannot read native library destination '" + destination.string() + "'";
                return false;
            }
            if (*existing != *bytes) {
                error = "native library destination '" + destination.string() + "' differs from toolchain copy";
                return false;
            }
            continue;
        }
        stages.push_back({source, destination, *bytes});
    }
    return true;
}

void removeStagedFiles(const std::vector<fs::path>& staged) {
    for (const auto& path : staged) {
        std::error_code ec;
        fs::remove(path, ec);
    }
}

bool stageNativeLibraries(const std::vector<NativeStage>& stages, std::vector<fs::path>& staged,
                          std::string& error) {
    for (const auto& stage : stages) {
        fs::path temp;
        bool written = false;
        int openError = 0;
        for (int attempt = 0; attempt < 1000; ++attempt) {
            temp = stage.destination;
            temp += ".nifec-tmp-" + std::to_string(attempt);
            if (writeFileExclusive(temp, stage.data, openError)) {
                written = true;
                break;
            }
            if (openError != EEXIST) break;
        }
        if (!written) {
            removeStagedFiles(staged);
            staged.clear();
            error = "cannot stage native library '" + stage.source.string() + "'";
            return false;
        }
        std::error_code ec;
        fs::rename(temp, stage.destination, ec);
        if (ec) {
            std::error_code removeEc;
            fs::remove(temp, removeEc);
            removeStagedFiles(staged);
            staged.clear();
            error = "cannot stage native library '" + stage.source.string() + "'";
            return false;
        }
        staged.push_back(stage.destination);
    }
    return true;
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
        std::set<std::string> fileAliases;
        for (const auto& import : file.usings) {
            if (!import.alias.empty()) fileAliases.insert(import.alias);
        }
        for (const auto& import : file.usings) {
            const std::string root = usingFirstSegment(import.path);
            if (!root.empty() && !fileAliases.contains(root)) libraries.push_back(root);
        }
        for (auto& def : file.structs) program.structs.push_back(std::move(def));
        for (auto& def : file.enums) program.enums.push_back(std::move(def));
        for (auto& fn : file.functions) program.functions.push_back(std::move(fn));
        for (auto& decl : file.constants) program.constants.push_back(std::move(decl));
        for (auto& decl : file.delegates) program.delegates.push_back(std::move(decl));
        for (auto& decl : file.operators) program.operators.push_back(std::move(decl));
        for (auto& def : file.interfaces) program.interfaces.push_back(std::move(def));
        for (auto& def : file.impls) program.impls.push_back(std::move(def));
        const int structTemplateBase = static_cast<int>(program.structTemplates.size());
        for (auto& def : file.structTemplates) {
            for (auto& method : def->methods) {
                if (method->ownerTemplateIndex >= 0) method->ownerTemplateIndex += structTemplateBase;
            }
            program.structTemplates.push_back(std::move(def));
        }
        const int enumTemplateBase = static_cast<int>(program.enumTemplates.size());
        for (auto& def : file.enumTemplates) {
            for (auto& method : def->methods) {
                if (method->ownerTemplateIndex >= 0) method->ownerTemplateIndex += enumTemplateBase;
            }
            program.enumTemplates.push_back(std::move(def));
        }
        for (auto& fn : file.functionTemplates) program.functionTemplates.push_back(std::move(fn));
        for (auto& decl : file.delegateTemplates) program.delegateTemplates.push_back(std::move(decl));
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
    if (!opts.nativeDir.empty() && !fs::is_directory(opts.nativeDir)) {
        std::cerr << "nifec: not a native directory: '" << opts.nativeDir.string() << "'\n";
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
        bool coveredByProvidedNamespace = false;
        for (const auto& ns : provided) {
            if (ns.size() > name.size() && ns.compare(0, name.size(), name) == 0 &&
                ns[name.size()] == '.') {
                coveredByProvidedNamespace = true;
                break;
            }
        }
        if (!validLibraryName(name)) {
            std::cerr << "nifec: invalid library name '" << name << "'\n";
            return 1;
        }
        if (opts.libraryDir.empty()) opts.libraryDir = libraryDir(argv[0]);
        const auto path = opts.libraryDir / (name + ".nife");
        const bool libraryExists = !opts.libraryDir.empty() && fs::is_regular_file(path);
        if (coveredByProvidedNamespace && !libraryExists) continue;
        if (!libraryExists) {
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

    std::vector<NativeStage> nativeStages;
    std::vector<fs::path> stagedFiles;
    if (!opts.shared && !module.imports.empty()) {
        const fs::path nativeRoot = opts.nativeDir.empty() ? nativeDir(argv[0], target) : opts.nativeDir;
        std::string stagingError;
        if (!prepareNativeStaging(outputPath, module.imports, nativeRoot, opts.inputs, nativeStages, stagingError)) {
            std::cerr << "nifec: " << stagingError << "\n";
            return 1;
        }
        if (!stageNativeLibraries(nativeStages, stagedFiles, stagingError)) {
            std::cerr << "nifec: " << stagingError << "\n";
            return 1;
        }
    }

    if (!writeFile(outputPath, image)) {
        removeStagedFiles(stagedFiles);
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
