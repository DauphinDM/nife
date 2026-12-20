#include "manifest.hpp"
#include "nifeweb_pack.h"
#include "scaffold.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#ifndef NIFEWEB_PACK_VERSION
#define NIFEWEB_PACK_VERSION "0.8.1"
#endif

namespace {

namespace fs = std::filesystem;

struct AssetSource {
    std::string path;
    fs::path diskPath;
    std::vector<std::uint8_t> data;
};

struct CollectContext {
    fs::path webRoot;
    fs::path canonicalWebRoot;
    std::vector<AssetSource> assets;
    std::uint64_t totalData = 0;
};

void printUsage(std::ostream& out) {
    out << "usage: nifeweb-pack --version\n"
           "       nifeweb-pack create <dir> --name <Name>\n"
           "       nifeweb-pack pack <dir> -o <file.nwap>\n"
           "       nifeweb-pack inspect <file.nwap> [--json]\n";
}

void appendUnsigned(std::string& out, std::uint64_t value) {
    char buffer[32];
    std::size_t count = 0;
    do {
        buffer[count++] = static_cast<char>('0' + (value % 10));
        value /= 10;
    } while (value != 0);
    while (count > 0) {
        out.push_back(buffer[--count]);
    }
}

std::string hexCrc(std::uint32_t value) {
    char buffer[16];
    std::snprintf(buffer, sizeof buffer, "0x%08x",
                  static_cast<unsigned int>(value));
    return std::string(buffer);
}

bool pathHasPrefix(const fs::path& path, const fs::path& base) {
    auto p = path.begin();
    auto b = base.begin();
    for (; b != base.end(); ++b, ++p) {
        if (p == path.end() || *p != *b) {
            return false;
        }
    }
    return true;
}

bool sameFile(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    if (fs::exists(a, ec) && !ec && fs::exists(b, ec) && !ec &&
        fs::equivalent(a, b, ec) && !ec) {
        return true;
    }
    ec.clear();
    const fs::path ca = fs::weakly_canonical(a, ec);
    if (ec) {
        return false;
    }
    const fs::path cb = fs::weakly_canonical(b, ec);
    return !ec && ca == cb;
}

bool readAssetFile(const fs::path& path, const std::string& rel,
                   std::vector<std::uint8_t>& out, std::string& error) {
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(path, ec);
    if (ec) {
        error = "cannot inspect asset '" + rel + "': " + ec.message();
        return false;
    }
    if (fs::is_symlink(status)) {
        error = "symlink not allowed under web root: " + rel;
        return false;
    }
    if (!fs::is_regular_file(status)) {
        error = "asset is not a regular file: " + rel;
        return false;
    }
    const std::uintmax_t size = fs::file_size(path, ec);
    if (ec) {
        error = "cannot size asset '" + rel + "': " + ec.message();
        return false;
    }
    if (size > nifeweb::kPackMaxFileSize) {
        error = "asset exceeds the 64 MiB pack cap: " + rel;
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "cannot open asset '" + rel + "'";
        return false;
    }
    out.resize(static_cast<std::size_t>(size));
    if (size > 0) {
        in.read(reinterpret_cast<char*>(out.data()),
                static_cast<std::streamsize>(size));
        if (in.gcount() != static_cast<std::streamsize>(size)) {
            error = "cannot read asset '" + rel + "' or file size changed";
            return false;
        }
    }
    if (in.peek() != std::char_traits<char>::eof()) {
        error = "asset changed while reading: " + rel;
        return false;
    }
    return true;
}

bool collectDirectory(CollectContext& ctx, const fs::path& directory,
                      const std::string& prefix, std::string& error) {
    std::error_code ec;
    fs::directory_iterator it(directory, ec);
    if (ec) {
        error = "cannot read web directory '" + directory.string() +
                "': " + ec.message();
        return false;
    }
    const fs::directory_iterator end;
    while (it != end) {
        const fs::directory_entry& entry = *it;
        const fs::path entryPath = entry.path();
        const std::string name = entryPath.filename().string();
        if (name.empty()) {
            error = "empty path component under web root";
            return false;
        }
        const std::string rel = prefix.empty() ? name : prefix + "/" + name;
        std::error_code statusEc;
        const fs::file_status status = fs::symlink_status(entryPath, statusEc);
        if (statusEc) {
            error = "cannot inspect web path '" + rel + "': " +
                    statusEc.message();
            return false;
        }
        if (fs::is_symlink(status)) {
            error = "symlink not allowed under web root: " + rel;
            return false;
        }
        std::error_code canonEc;
        const fs::path canonicalEntry = fs::weakly_canonical(entryPath, canonEc);
        if (canonEc) {
            error = "cannot resolve web path '" + rel + "': " + canonEc.message();
            return false;
        }
        if (canonicalEntry == ctx.canonicalWebRoot ||
            !pathHasPrefix(canonicalEntry, ctx.canonicalWebRoot)) {
            error = "web path escapes the web root: " + rel;
            return false;
        }
        if (rel.size() > nifeweb::kPackMaxPathBytes) {
            error = "asset path exceeds 512 bytes: " + rel;
            return false;
        }
        if (!nifeweb::isValidAssetPath(rel)) {
            error = "invalid canonical asset path: " + rel;
            return false;
        }
        if (fs::is_directory(status)) {
            if (!collectDirectory(ctx, entryPath, rel, error)) {
                return false;
            }
        } else if (fs::is_regular_file(status)) {
            const nifeweb::MimeId mime = nifeweb::mimeIdForPath(rel);
            if (mime == nifeweb::MimeId::Invalid) {
                error = "unsupported asset extension: " + rel;
                return false;
            }
            if (ctx.assets.size() >= nifeweb::kPackMaxEntries) {
                error = "web root exceeds the 4096-entry cap";
                return false;
            }
            const std::uintmax_t size = fs::file_size(entryPath, ec);
            if (ec) {
                error = "cannot size asset '" + rel + "': " + ec.message();
                return false;
            }
            if (size > nifeweb::kPackMaxFileSize ||
                ctx.totalData > nifeweb::kPackMaxFileSize - size) {
                error = "assets exceed the 64 MiB pack cap: " + rel;
                return false;
            }
            ctx.totalData += size;
            std::vector<std::uint8_t> data;
            if (!readAssetFile(entryPath, rel, data, error)) {
                return false;
            }
            if (!nifeweb::hasValidSignature(mime, data)) {
                if (nifeweb::isTextMime(mime)) {
                    error = "text asset is not valid UTF-8 or contains NUL: " + rel;
                } else if (mime == nifeweb::MimeId::Png) {
                    error = "PNG asset has an invalid signature: " + rel;
                } else {
                    error = "JPEG asset has an invalid signature: " + rel;
                }
                return false;
            }
            AssetSource source;
            source.path = rel;
            source.diskPath = entryPath;
            source.data = std::move(data);
            ctx.assets.push_back(std::move(source));
        } else {
            error = "unsupported file type under web root: " + rel;
            return false;
        }
        it.increment(ec);
        if (ec) {
            error = "cannot read web directory '" + directory.string() +
                    "': " + ec.message();
            return false;
        }
    }
    return true;
}

bool collectProject(const fs::path& projectDir, nifewebpack::Manifest& manifest,
                    std::vector<AssetSource>& assets, fs::path& canonicalWebRoot,
                    fs::path& manifestPath, std::string& error) {
    if (projectDir.empty()) {
        error = "project directory is empty";
        return false;
    }
    std::error_code ec;
    const fs::file_status projectStatus = fs::symlink_status(projectDir, ec);
    if (ec) {
        if (ec == std::errc::no_such_file_or_directory) {
            error = "project directory does not exist: " + projectDir.string();
        } else {
            error = "cannot inspect project directory '" + projectDir.string() +
                    "': " + ec.message();
        }
        return false;
    }
    if (projectStatus.type() == fs::file_type::not_found ||
        projectStatus.type() == fs::file_type::none) {
        error = "project directory does not exist: " + projectDir.string();
        return false;
    }
    if (fs::is_symlink(projectStatus)) {
        error = "project directory must not be a symlink: " + projectDir.string();
        return false;
    }
    if (!fs::is_directory(projectStatus)) {
        error = "project path is not a directory: " + projectDir.string();
        return false;
    }
    manifestPath = projectDir / nifeweb::kManifestFileName;
    if (!nifewebpack::loadManifestFile(manifestPath, manifest, error)) {
        return false;
    }
    const fs::path webRoot = projectDir / "web";
    const fs::file_status webStatus = fs::symlink_status(webRoot, ec);
    if (ec) {
        if (ec == std::errc::no_such_file_or_directory) {
            error = "missing web root: " + webRoot.string();
        } else {
            error = "cannot inspect web root '" + webRoot.string() +
                    "': " + ec.message();
        }
        return false;
    }
    if (webStatus.type() == fs::file_type::not_found ||
        webStatus.type() == fs::file_type::none) {
        error = "missing web root: " + webRoot.string();
        return false;
    }
    if (fs::is_symlink(webStatus)) {
        error = "web root must not be a symlink: " + webRoot.string();
        return false;
    }
    if (!fs::is_directory(webStatus)) {
        error = "web root is not a directory: " + webRoot.string();
        return false;
    }
    canonicalWebRoot = fs::canonical(webRoot, ec);
    if (ec) {
        error = "cannot resolve web root '" + webRoot.string() +
                "': " + ec.message();
        return false;
    }
    CollectContext ctx;
    ctx.webRoot = webRoot;
    ctx.canonicalWebRoot = canonicalWebRoot;
    if (!collectDirectory(ctx, webRoot, "", error)) {
        return false;
    }
    if (ctx.assets.empty()) {
        error = "web root contains no packable assets";
        return false;
    }
    bool entryFound = false;
    for (const AssetSource& source : ctx.assets) {
        if (source.path == manifest.entry) {
            entryFound = true;
            break;
        }
    }
    if (!entryFound) {
        error = "manifest entry '" + manifest.entry +
                "' does not exist under the web root";
        return false;
    }
    assets = std::move(ctx.assets);
    return true;
}

bool writePackAtomic(const fs::path& destination,
                     std::span<const std::uint8_t> bytes, std::string& error) {
    const fs::path parent =
        destination.has_parent_path() ? destination.parent_path() : fs::path(".");
#ifdef _WIN32
    for (int attempt = 0; attempt < 1000; ++attempt) {
        const fs::path temp =
            parent / (".nifeweb-pack-tmp-" + std::to_string(attempt));
        const std::wstring tempName = temp.wstring();
        HANDLE handle = CreateFileW(tempName.c_str(), GENERIC_WRITE, 0, nullptr,
                                    CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE) {
            const DWORD last = GetLastError();
            if (last == ERROR_FILE_EXISTS || last == ERROR_ALREADY_EXISTS) {
                continue;
            }
            error = "cannot create temporary output file in '" + parent.string() +
                    "': " +
                    std::error_code(static_cast<int>(last), std::system_category())
                        .message();
            return false;
        }
        bool ok = true;
        DWORD writeError = 0;
        std::size_t written = 0;
        while (written < bytes.size()) {
            const std::size_t remaining = bytes.size() - written;
            const DWORD chunk = static_cast<DWORD>(
                std::min<std::size_t>(remaining, 1u << 20));
            DWORD count = 0;
            if (!WriteFile(handle, bytes.data() + written, chunk, &count,
                           nullptr) ||
                count == 0) {
                writeError = GetLastError();
                ok = false;
                break;
            }
            written += count;
        }
        if (!CloseHandle(handle) && ok) {
            writeError = GetLastError();
            ok = false;
        }
        if (!ok) {
            DeleteFileW(tempName.c_str());
            error = "cannot write output file: " +
                    std::error_code(static_cast<int>(writeError),
                                    std::system_category())
                        .message();
            return false;
        }
        const std::wstring destinationName = destination.wstring();
        if (!MoveFileExW(tempName.c_str(), destinationName.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            const DWORD last = GetLastError();
            DeleteFileW(tempName.c_str());
            error = "cannot replace output file '" + destination.string() +
                    "': " +
                    std::error_code(static_cast<int>(last), std::system_category())
                        .message();
            return false;
        }
        return true;
    }
    error = "cannot create unique temporary output file in '" + parent.string() +
            "'";
    return false;
#else
    for (int attempt = 0; attempt < 1000; ++attempt) {
        const fs::path temp =
            parent / (".nifeweb-pack-tmp-" + std::to_string(attempt));
        const std::string tempName = temp.string();
        const int fd = ::open(tempName.c_str(),
                              O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (fd < 0) {
            if (errno == EEXIST) {
                continue;
            }
            error = "cannot create temporary output file in '" + parent.string() +
                    "': " + std::strerror(errno);
            return false;
        }
        bool ok = true;
        int writeError = 0;
        std::size_t written = 0;
        while (written < bytes.size()) {
            const std::size_t remaining = bytes.size() - written;
            const std::size_t chunk =
                std::min<std::size_t>(remaining, 1u << 20);
            const ssize_t count =
                ::write(fd, bytes.data() + written, chunk);
            if (count < 0) {
                if (errno == EINTR) {
                    continue;
                }
                writeError = errno;
                ok = false;
                break;
            }
            if (count == 0) {
                writeError = EIO;
                ok = false;
                break;
            }
            written += static_cast<std::size_t>(count);
        }
        if (::close(fd) != 0 && ok) {
            writeError = errno;
            ok = false;
        }
        if (!ok) {
            ::unlink(tempName.c_str());
            error = "cannot write output file: " + std::string(std::strerror(writeError));
            return false;
        }
        const std::string destinationName = destination.string();
        if (::rename(tempName.c_str(), destinationName.c_str()) != 0) {
            const int renameError = errno;
            ::unlink(tempName.c_str());
            error = "cannot replace output file '" + destination.string() +
                    "': " + std::strerror(renameError);
            return false;
        }
        return true;
    }
    error = "cannot create unique temporary output file in '" + parent.string() +
            "'";
    return false;
#endif
}

int createCommand(int argc, char** argv) {
    std::string directory;
    std::string name;
    bool haveDirectory = false;
    bool haveName = false;
    for (int i = 0; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--name") {
            if (haveName) {
                std::cerr << "nifeweb-pack: duplicate --name\n";
                return 2;
            }
            if (i + 1 >= argc) {
                std::cerr << "nifeweb-pack: missing value after --name\n";
                return 2;
            }
            name = argv[++i];
            haveName = true;
        } else if (arg.rfind("--name=", 0) == 0) {
            if (haveName) {
                std::cerr << "nifeweb-pack: duplicate --name\n";
                return 2;
            }
            name = arg.substr(7);
            haveName = true;
        } else if (!arg.empty() && arg[0] == '-' && arg != "-") {
            std::cerr << "nifeweb-pack: unknown option '" << arg << "'\n";
            return 2;
        } else {
            if (haveDirectory) {
                std::cerr << "nifeweb-pack: create accepts one directory\n";
                return 2;
            }
            directory = arg;
            haveDirectory = true;
        }
    }
    if (!haveDirectory || !haveName) {
        std::cerr << "nifeweb-pack: usage: nifeweb-pack create <dir> --name <Name>\n";
        return 2;
    }
    std::string error;
    if (!nifewebpack::createScaffold(fs::path(directory), name, error)) {
        std::cerr << "nifeweb-pack: " << error << "\n";
        return 1;
    }
    std::cout << "created " << directory << "\n";
    return 0;
}

int packCommand(int argc, char** argv) {
    std::string directory;
    std::string output;
    bool haveDirectory = false;
    bool haveOutput = false;
    for (int i = 0; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "-o" || arg == "--output") {
            if (haveOutput) {
                std::cerr << "nifeweb-pack: duplicate output option\n";
                return 2;
            }
            if (i + 1 >= argc) {
                std::cerr << "nifeweb-pack: missing value after " << arg << "\n";
                return 2;
            }
            output = argv[++i];
            haveOutput = true;
        } else if (!arg.empty() && arg[0] == '-' && arg != "-") {
            std::cerr << "nifeweb-pack: unknown option '" << arg << "'\n";
            return 2;
        } else {
            if (haveDirectory) {
                std::cerr << "nifeweb-pack: pack accepts one directory\n";
                return 2;
            }
            directory = arg;
            haveDirectory = true;
        }
    }
    if (!haveDirectory || !haveOutput) {
        std::cerr << "nifeweb-pack: usage: nifeweb-pack pack <dir> -o <file.nwap>\n";
        return 2;
    }
    if (output.empty() || output.back() == '/'
#ifdef _WIN32
        || output.back() == '\\'
#endif
    ) {
        std::cerr << "nifeweb-pack: output path must name a file\n";
        return 1;
    }
    const fs::path outPath(output);
    if (outPath.filename().empty() || outPath.filename() == "." ||
        outPath.filename() == "..") {
        std::cerr << "nifeweb-pack: invalid output path\n";
        return 1;
    }

    nifewebpack::Manifest manifest;
    std::vector<AssetSource> assets;
    fs::path canonicalWebRoot;
    fs::path manifestPath;
    std::string error;
    if (!collectProject(fs::path(directory), manifest, assets, canonicalWebRoot,
                        manifestPath, error)) {
        std::cerr << "nifeweb-pack: " << error << "\n";
        return 1;
    }

    const fs::path parent =
        outPath.has_parent_path() ? outPath.parent_path() : fs::path(".");
    std::error_code ec;
    const fs::file_status parentStatus = fs::status(parent, ec);
    if (ec || !fs::is_directory(parentStatus)) {
        std::cerr << "nifeweb-pack: output directory does not exist: "
                  << parent.string() << "\n";
        return 1;
    }
    const fs::file_status outStatus = fs::symlink_status(outPath, ec);
    if (ec && ec != std::errc::no_such_file_or_directory) {
        std::cerr << "nifeweb-pack: cannot inspect output '" << output
                  << "': " << ec.message() << "\n";
        return 1;
    }
    if (!ec && outStatus.type() != fs::file_type::not_found &&
        outStatus.type() != fs::file_type::none) {
        if (fs::is_symlink(outStatus)) {
            std::cerr << "nifeweb-pack: output must not be a symlink: " << output
                      << "\n";
            return 1;
        }
        if (!fs::is_regular_file(outStatus)) {
            std::cerr << "nifeweb-pack: output must be a regular file: " << output
                      << "\n";
            return 1;
        }
    }
    const fs::path outCanonical = fs::weakly_canonical(outPath, ec);
    if (ec) {
        std::cerr << "nifeweb-pack: cannot resolve output '" << output
                  << "': " << ec.message() << "\n";
        return 1;
    }
    if (pathHasPrefix(outCanonical, canonicalWebRoot)) {
        std::cerr << "nifeweb-pack: output must be outside the web root: "
                  << output << "\n";
        return 1;
    }
    if (sameFile(outPath, manifestPath)) {
        std::cerr << "nifeweb-pack: output would overwrite input manifest: "
                  << output << "\n";
        return 1;
    }
    for (const AssetSource& source : assets) {
        if (sameFile(outPath, source.diskPath)) {
            std::cerr << "nifeweb-pack: output would overwrite input asset: "
                      << source.path << "\n";
            return 1;
        }
    }

    std::vector<nifeweb::PackDataEntry> entries;
    entries.reserve(assets.size());
    for (const AssetSource& source : assets) {
        entries.push_back(nifeweb::PackDataEntry{
            source.path,
            std::span<const std::uint8_t>(source.data.data(), source.data.size())});
    }
    std::vector<std::uint8_t> image;
    try {
        image = nifeweb::buildPack(entries, manifest.entry);
        (void)nifeweb::parsePack(image);
    } catch (const nifeweb::PackError& packError) {
        std::cerr << "nifeweb-pack: " << packError.what() << "\n";
        return 1;
    }
    if (!writePackAtomic(outPath, image, error)) {
        std::cerr << "nifeweb-pack: " << error << "\n";
        return 1;
    }
    std::cout << "wrote " << output << " (" << image.size() << " bytes, "
              << assets.size() << " entries)\n";
    return 0;
}

int inspectCommand(int argc, char** argv) {
    std::string input;
    bool haveInput = false;
    bool json = false;
    bool sawJson = false;
    for (int i = 0; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--json") {
            if (sawJson) {
                std::cerr << "nifeweb-pack: duplicate --json\n";
                return 2;
            }
            sawJson = true;
            json = true;
        } else if (!arg.empty() && arg[0] == '-' && arg != "-") {
            std::cerr << "nifeweb-pack: unknown option '" << arg << "'\n";
            return 2;
        } else {
            if (haveInput) {
                std::cerr << "nifeweb-pack: inspect accepts one pack file\n";
                return 2;
            }
            input = arg;
            haveInput = true;
        }
    }
    if (!haveInput) {
        std::cerr << "nifeweb-pack: usage: nifeweb-pack inspect <file.nwap> [--json]\n";
        return 2;
    }
    std::vector<std::uint8_t> bytes;
    nifeweb::PackView view;
    try {
        bytes = nifeweb::readPackFileBytes(input);
        view = nifeweb::parsePack(bytes);
    } catch (const nifeweb::PackError& packError) {
        std::cerr << "nifeweb-pack: " << packError.what() << "\n";
        return 1;
    }
    if (view.entryIndex >= view.entries.size()) {
        std::cerr << "nifeweb-pack: pack entry_index is out of range\n";
        return 1;
    }
    const nifeweb::PackEntry& entry = view.entries[view.entryIndex];
    if (json) {
        std::string out;
        out.reserve(256 + view.entries.size() * 160);
        out += "{\n";
        out += "  \"format\": \"NWPK\",\n";
        out += "  \"version\": ";
        appendUnsigned(out, nifeweb::kPackVersion);
        out += ",\n";
        out += "  \"flags\": 0,\n";
        out += "  \"file_size\": ";
        appendUnsigned(out, bytes.size());
        out += ",\n";
        out += "  \"payload_offset\": ";
        appendUnsigned(out, view.payloadOffset);
        out += ",\n";
        out += "  \"entry_count\": ";
        appendUnsigned(out, view.entryCount);
        out += ",\n";
        out += "  \"entry_index\": ";
        appendUnsigned(out, view.entryIndex);
        out += ",\n";
        out += "  \"entry\": \"";
        out += nifewebpack::escapeJsonString(entry.path);
        out += "\",\n";
        out += "  \"entries\": [\n";
        for (std::size_t i = 0; i < view.entries.size(); ++i) {
            const nifeweb::PackEntry& item = view.entries[i];
            out += "    {\n";
            out += "      \"path\": \"";
            out += nifewebpack::escapeJsonString(item.path);
            out += "\",\n";
            out += "      \"mime_id\": ";
            appendUnsigned(out, static_cast<std::uint8_t>(item.mime));
            out += ",\n";
            out += "      \"mime_type\": \"";
            out += nifewebpack::escapeJsonString(
                nifeweb::mimeType(item.mime) != nullptr
                    ? nifeweb::mimeType(item.mime)
                    : "");
            out += "\",\n";
            out += "      \"data_offset\": ";
            appendUnsigned(out, item.dataOffset);
            out += ",\n";
            out += "      \"data_size\": ";
            appendUnsigned(out, item.dataSize);
            out += ",\n";
            out += "      \"crc32\": ";
            appendUnsigned(out, item.crc32);
            out += "\n";
            out += "    }";
            if (i + 1 < view.entries.size()) {
                out += ",";
            }
            out += "\n";
        }
        out += "  ]\n";
        out += "}\n";
        std::cout << out;
    } else {
        std::cout << "format: NWPK\n"
                  << "version: " << nifeweb::kPackVersion << "\n"
                  << "flags: 0\n"
                  << "file_size: " << bytes.size() << "\n"
                  << "payload_offset: " << view.payloadOffset << "\n"
                  << "entry_count: " << view.entryCount << "\n"
                  << "entry_index: " << view.entryIndex << "\n"
                  << "entry: " << entry.path << "\n"
                  << "entries:\n";
        for (const nifeweb::PackEntry& item : view.entries) {
            std::cout << "  " << item.path << "\n"
                      << "    mime_id: "
                      << static_cast<unsigned int>(
                             static_cast<std::uint8_t>(item.mime))
                      << "\n"
                      << "    mime_type: "
                      << (nifeweb::mimeType(item.mime) != nullptr
                              ? nifeweb::mimeType(item.mime)
                              : "")
                      << "\n"
                      << "    data_offset: " << item.dataOffset << "\n"
                      << "    data_size: " << item.dataSize << "\n"
                      << "    crc32: " << hexCrc(item.crc32) << "\n";
        }
    }
    return 0;
}

int run(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "nifeweb-pack: missing command\n";
        printUsage(std::cerr);
        return 2;
    }
    const std::string command = argv[1];
    if (command == "--version") {
        if (argc != 2) {
            std::cerr << "nifeweb-pack: --version does not accept arguments\n";
            return 2;
        }
        std::cout << "nifeweb-pack " << NIFEWEB_PACK_VERSION << "\n";
        return 0;
    }
    if (command == "--help" || command == "-h") {
        printUsage(std::cout);
        return 0;
    }
    if (command == "create") {
        return createCommand(argc - 2, argv + 2);
    }
    if (command == "pack") {
        return packCommand(argc - 2, argv + 2);
    }
    if (command == "inspect") {
        return inspectCommand(argc - 2, argv + 2);
    }
    std::cerr << "nifeweb-pack: unknown command '" << command << "'\n";
    printUsage(std::cerr);
    return 2;
}

}

int main(int argc, char** argv) {
    try {
        return run(argc, argv);
    } catch (const std::exception& error) {
        std::cerr << "nifeweb-pack: " << error.what() << "\n";
        return 1;
    } catch (...) {
        std::cerr << "nifeweb-pack: unknown error\n";
        return 1;
    }
}
