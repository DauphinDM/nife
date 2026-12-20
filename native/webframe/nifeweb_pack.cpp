#include "nifeweb_pack.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>

namespace nifeweb {
namespace {

constexpr std::uint8_t kMimeHtml = 1;
constexpr std::uint8_t kMimeCss = 2;
constexpr std::uint8_t kMimeJavaScript = 3;
constexpr std::uint8_t kMimeJson = 4;
constexpr std::uint8_t kMimeSvg = 5;
constexpr std::uint8_t kMimePng = 6;
constexpr std::uint8_t kMimeJpeg = 7;

constexpr std::array<std::uint8_t, 8> kPngSignature = {0x89, 0x50, 0x4E,
                                                       0x47, 0x0D, 0x0A,
                                                       0x1A, 0x0A};
constexpr std::array<std::uint8_t, 3> kJpegSignature = {0xFF, 0xD8, 0xFF};

std::uint16_t readLe16(const std::uint8_t *p) noexcept {
    return static_cast<std::uint16_t>(p[0]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8);
}

std::uint32_t readLe32(const std::uint8_t *p) noexcept {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

std::uint64_t readLe64(const std::uint8_t *p) noexcept {
    return static_cast<std::uint64_t>(readLe32(p)) |
           (static_cast<std::uint64_t>(readLe32(p + 4)) << 32);
}

void writeLe16(std::uint8_t *p, std::uint16_t value) noexcept {
    p[0] = static_cast<std::uint8_t>(value & 0xFFu);
    p[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
}

void writeLe32(std::uint8_t *p, std::uint32_t value) noexcept {
    p[0] = static_cast<std::uint8_t>(value & 0xFFu);
    p[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    p[3] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
}

void writeLe64(std::uint8_t *p, std::uint64_t value) noexcept {
    writeLe32(p, static_cast<std::uint32_t>(value & 0xFFFFFFFFu));
    writeLe32(p + 4, static_cast<std::uint32_t>(value >> 32));
}

bool allZero(std::span<const std::uint8_t> data) noexcept {
    for (std::uint8_t byte : data) {
        if (byte != 0) {
            return false;
        }
    }
    return true;
}

std::uint64_t alignUp16(std::uint64_t value) noexcept {
    return (value + (kPackAlignment - 1)) & ~static_cast<std::uint64_t>(kPackAlignment - 1);
}

bool validMimeByte(std::uint8_t raw) noexcept {
    return mimeType(static_cast<MimeId>(raw)) != nullptr;
}

} // namespace

const char *mimeType(MimeId id) noexcept {
    switch (id) {
    case MimeId::Html:
        return "text/html; charset=utf-8";
    case MimeId::Css:
        return "text/css; charset=utf-8";
    case MimeId::JavaScript:
        return "text/javascript; charset=utf-8";
    case MimeId::Json:
        return "application/json; charset=utf-8";
    case MimeId::Svg:
        return "image/svg+xml";
    case MimeId::Png:
        return "image/png";
    case MimeId::Jpeg:
        return "image/jpeg";
    case MimeId::Invalid:
        break;
    }
    return nullptr;
}

bool isTextMime(MimeId id) noexcept {
    switch (id) {
    case MimeId::Html:
    case MimeId::Css:
    case MimeId::JavaScript:
    case MimeId::Json:
    case MimeId::Svg:
        return true;
    default:
        return false;
    }
}

bool isValidPathByte(unsigned char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-' ||
           c == '/';
}

MimeId mimeIdForPath(std::string_view path) noexcept {
    const std::size_t slash = path.find_last_of('/');
    const std::size_t dot = path.find_last_of('.');
    if (dot == std::string_view::npos ||
        (slash != std::string_view::npos && dot < slash)) {
        return MimeId::Invalid;
    }
    const std::string_view ext = path.substr(dot);
    if (ext == ".html") {
        return MimeId::Html;
    }
    if (ext == ".css") {
        return MimeId::Css;
    }
    if (ext == ".js") {
        return MimeId::JavaScript;
    }
    if (ext == ".json") {
        return MimeId::Json;
    }
    if (ext == ".svg") {
        return MimeId::Svg;
    }
    if (ext == ".png") {
        return MimeId::Png;
    }
    if (ext == ".jpg" || ext == ".jpeg") {
        return MimeId::Jpeg;
    }
    return MimeId::Invalid;
}

bool isValidAssetPath(std::string_view path) noexcept {
    if (path.empty() || path.size() > kPackMaxPathBytes) {
        return false;
    }
    if (path == kManifestFileName) {
        return false;
    }
    if (path.front() == '/' || path.back() == '/') {
        return false;
    }
    for (char ch : path) {
        if (!isValidPathByte(static_cast<unsigned char>(ch))) {
            return false;
        }
    }
    std::size_t start = 0;
    while (true) {
        const std::size_t slash = path.find('/', start);
        const std::string_view segment =
            path.substr(start, slash == std::string_view::npos
                                   ? std::string_view::npos
                                   : slash - start);
        if (segment.empty() || segment == "." || segment == "..") {
            return false;
        }
        if (slash == std::string_view::npos) {
            break;
        }
        start = slash + 1;
    }
    return true;
}

bool isValidUtf8NoNul(std::span<const std::uint8_t> data) noexcept {
    std::size_t i = 0;
    const std::size_t n = data.size();
    while (i < n) {
        const std::uint8_t c = data[i];
        if (c == 0) {
            return false;
        }
        if (c < 0x80) {
            ++i;
            continue;
        }
        if (c >= 0xC2 && c <= 0xDF) {
            if (i + 1 >= n || (data[i + 1] & 0xC0) != 0x80) {
                return false;
            }
            i += 2;
            continue;
        }
        if (c >= 0xE0 && c <= 0xEF) {
            if (i + 2 >= n) {
                return false;
            }
            const std::uint8_t c1 = data[i + 1];
            const std::uint8_t c2 = data[i + 2];
            if ((c2 & 0xC0) != 0x80) {
                return false;
            }
            if (c == 0xE0) {
                if (c1 < 0xA0 || c1 > 0xBF) {
                    return false;
                }
            } else if (c == 0xED) {
                if (c1 < 0x80 || c1 > 0x9F) {
                    return false;
                }
            } else if ((c1 & 0xC0) != 0x80) {
                return false;
            }
            i += 3;
            continue;
        }
        if (c >= 0xF0 && c <= 0xF4) {
            if (i + 3 >= n) {
                return false;
            }
            const std::uint8_t c1 = data[i + 1];
            const std::uint8_t c2 = data[i + 2];
            const std::uint8_t c3 = data[i + 3];
            if ((c2 & 0xC0) != 0x80 || (c3 & 0xC0) != 0x80) {
                return false;
            }
            if (c == 0xF0) {
                if (c1 < 0x90 || c1 > 0xBF) {
                    return false;
                }
            } else if (c == 0xF4) {
                if (c1 < 0x80 || c1 > 0x8F) {
                    return false;
                }
            } else if ((c1 & 0xC0) != 0x80) {
                return false;
            }
            i += 4;
            continue;
        }
        return false;
    }
    return true;
}

bool hasValidSignature(MimeId id, std::span<const std::uint8_t> data) noexcept {
    if (isTextMime(id)) {
        return isValidUtf8NoNul(data);
    }
    if (id == MimeId::Png) {
        return data.size() >= kPngSignature.size() &&
               std::memcmp(data.data(), kPngSignature.data(),
                           kPngSignature.size()) == 0;
    }
    if (id == MimeId::Jpeg) {
        return data.size() >= kJpegSignature.size() &&
               std::memcmp(data.data(), kJpegSignature.data(),
                           kJpegSignature.size()) == 0;
    }
    return false;
}

std::uint32_t crc32(std::span<const std::uint8_t> data) noexcept {
    static const std::array<std::uint32_t, 256> table = [] {
        std::array<std::uint32_t, 256> entries{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int bit = 0; bit < 8; ++bit) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            entries[i] = c;
        }
        return entries;
    }();
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::uint8_t byte : data) {
        crc = table[(crc ^ byte) & 0xFFu] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

const PackEntry *PackView::find(std::string_view path) const noexcept {
    std::size_t lo = 0;
    std::size_t hi = entries.size();
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo) / 2;
        const int cmp = entries[mid].path.compare(path);
        if (cmp == 0) {
            return &entries[mid];
        }
        if (cmp < 0) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return nullptr;
}

std::span<const std::uint8_t>
PackView::entryBytes(const PackEntry &entry) const noexcept {
    const std::uint64_t offset = entry.dataOffset;
    const std::uint64_t size = entry.dataSize;
    if (offset > bytes.size() || size > bytes.size() - offset) {
        return {};
    }
    return bytes.subspan(static_cast<std::size_t>(offset),
                         static_cast<std::size_t>(size));
}

bool PackView::verifyEntryCrc(const PackEntry &entry) const noexcept {
    const std::uint64_t offset = entry.dataOffset;
    const std::uint64_t size = entry.dataSize;
    if (offset > bytes.size() || size > bytes.size() - offset) {
        return false;
    }
    return crc32(entryBytes(entry)) == entry.crc32;
}

PackView parsePack(std::span<const std::uint8_t> bytes,
                   const PackValidateOptions &options) {
    if (bytes.size() < kPackHeaderSize) {
        throw PackError("pack is smaller than the 32-byte header");
    }
    if (bytes.size() > kPackMaxFileSize) {
        throw PackError("pack exceeds the 64 MiB file size cap");
    }
    if (std::memcmp(bytes.data(), "NWPK", 4) != 0) {
        throw PackError("pack magic is not NWPK");
    }
    const std::uint16_t version = readLe16(bytes.data() + 4);
    const std::uint16_t flags = readLe16(bytes.data() + 6);
    const std::uint32_t entryCount = readLe32(bytes.data() + 8);
    const std::uint32_t entryIndex = readLe32(bytes.data() + 12);
    const std::uint64_t fileSize = readLe64(bytes.data() + 16);
    const std::uint32_t payloadOffset = readLe32(bytes.data() + 24);
    const std::uint32_t reserved = readLe32(bytes.data() + 28);

    if (version != kPackVersion) {
        throw PackError("unsupported pack version (expected 1)");
    }
    if (flags != 0) {
        throw PackError("pack header flags must be zero");
    }
    if (reserved != 0) {
        throw PackError("pack header reserved field must be zero");
    }
    if (entryCount < 1 || entryCount > kPackMaxEntries) {
        throw PackError("pack entry_count must be 1..4096");
    }
    if (entryIndex >= entryCount) {
        throw PackError("pack entry_index is out of range");
    }
    if (fileSize != bytes.size()) {
        throw PackError("pack header file_size does not match actual file size");
    }
    if (payloadOffset < kPackHeaderSize ||
        payloadOffset % kPackAlignment != 0) {
        throw PackError("pack payload_offset must be 16-byte aligned and >= 32");
    }
    if (payloadOffset > fileSize) {
        throw PackError("pack payload_offset is past end of file");
    }

    PackView view;
    view.bytes = bytes;
    view.entryCount = entryCount;
    view.entryIndex = entryIndex;
    view.payloadOffset = payloadOffset;
    view.entries.reserve(entryCount);

    std::size_t cursor = kPackHeaderSize;
    for (std::uint32_t i = 0; i < entryCount; ++i) {
        if (cursor > payloadOffset ||
            payloadOffset - cursor < kPackRecordHeaderSize) {
            throw PackError("pack directory is truncated");
        }
        const std::uint8_t *record = bytes.data() + cursor;
        const std::uint16_t pathLength = readLe16(record);
        const std::uint8_t mimeRaw = record[2];
        const std::uint8_t recordFlags = record[3];
        const std::uint32_t dataOffset = readLe32(record + 4);
        const std::uint32_t dataSize = readLe32(record + 8);
        const std::uint32_t entryCrc = readLe32(record + 12);
        const std::uint32_t recordReserved = readLe32(record + 16);
        cursor += kPackRecordHeaderSize;

        if (pathLength < 1 || pathLength > kPackMaxPathBytes) {
            throw PackError("pack entry path length must be 1..512");
        }
        if (cursor > payloadOffset || payloadOffset - cursor < pathLength) {
            throw PackError("pack entry path crosses payload_offset");
        }
        const std::string_view path(
            reinterpret_cast<const char *>(bytes.data() + cursor), pathLength);
        cursor += pathLength;

        if (recordFlags != 0) {
            throw PackError("pack entry flags must be zero");
        }
        if (recordReserved != 0) {
            throw PackError("pack entry reserved field must be zero");
        }
        if (!validMimeByte(mimeRaw)) {
            throw PackError("pack entry has unknown mime_id");
        }
        const MimeId mime = static_cast<MimeId>(mimeRaw);
        if (!isValidAssetPath(path)) {
            throw PackError("pack entry has invalid canonical path");
        }
        if (path == kManifestFileName) {
            throw PackError("manifest webframe.json must not be a pack entry");
        }
        if (!view.entries.empty() &&
            view.entries.back().path.compare(path) >= 0) {
            throw PackError("pack entries are duplicated or not strictly sorted");
        }
        const MimeId expectedMime = mimeIdForPath(path);
        if (expectedMime == MimeId::Invalid) {
            throw PackError("pack entry has unsupported file extension");
        }
        if (expectedMime != mime) {
            throw PackError("pack entry mime_id does not match its extension");
        }
        if (dataOffset % kPackAlignment != 0) {
            throw PackError("pack entry data_offset is not 16-byte aligned");
        }
        if (dataOffset < payloadOffset || dataOffset > fileSize ||
            dataSize > fileSize - dataOffset) {
            throw PackError("pack entry data range is outside the file");
        }

        view.entries.push_back(PackEntry{path, mime, dataOffset, dataSize,
                                         entryCrc});
    }

    const std::uint64_t expectedPayload = alignUp16(cursor);
    if (expectedPayload != payloadOffset) {
        throw PackError("pack payload_offset does not match aligned directory end");
    }
    if (!allZero(bytes.subspan(cursor, payloadOffset - cursor))) {
        throw PackError("pack directory padding is not zero");
    }

    std::uint64_t expectedOffset = payloadOffset;
    for (std::size_t i = 0; i < view.entries.size(); ++i) {
        const PackEntry &entry = view.entries[i];
        if (entry.dataOffset != expectedOffset) {
            throw PackError("pack entry payloads are not stored contiguously in directory order");
        }
        const std::uint64_t end =
            static_cast<std::uint64_t>(entry.dataOffset) + entry.dataSize;
        if (end > fileSize || end > bytes.size()) {
            throw PackError("pack entry data range overflows file size");
        }
        const auto data = bytes.subspan(entry.dataOffset, entry.dataSize);
        if (options.verifyCrc && crc32(data) != entry.crc32) {
            throw PackError("pack entry CRC32 mismatch");
        }
        if (options.verifyContent && !hasValidSignature(entry.mime, data)) {
            throw PackError("pack entry content does not match its format");
        }
        if (i + 1 < view.entries.size()) {
            const std::uint64_t next = alignUp16(end);
            if (next > fileSize) {
                throw PackError("pack entry padding crosses end of file");
            }
            if (!allZero(bytes.subspan(static_cast<std::size_t>(end),
                                       static_cast<std::size_t>(next - end)))) {
                throw PackError("pack entry padding is not zero");
            }
            expectedOffset = next;
        } else if (end != fileSize) {
            throw PackError("pack has trailing bytes after the last entry");
        }
    }

    return view;
}

std::vector<std::uint8_t> readPackFileBytes(const std::string &path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(path, ec);
    if (ec) {
        throw PackError("cannot stat pack file: " + path + ": " + ec.message());
    }
    if (status.type() == fs::file_type::not_found) {
        throw PackError("pack file does not exist: " + path);
    }
    if (fs::is_symlink(status)) {
        throw PackError("pack path is a symlink: " + path);
    }
    if (!fs::is_regular_file(status)) {
        throw PackError("pack path is not a regular file: " + path);
    }
    const std::uintmax_t size = fs::file_size(path, ec);
    if (ec) {
        throw PackError("cannot size pack file: " + path + ": " + ec.message());
    }
    if (size > kPackMaxFileSize) {
        throw PackError("pack exceeds the 64 MiB file size cap");
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw PackError("cannot open pack file: " + path);
    }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    if (size > 0 &&
        (!in.read(reinterpret_cast<char *>(bytes.data()),
                  static_cast<std::streamsize>(size)) ||
         static_cast<std::uintmax_t>(in.gcount()) != size)) {
        throw PackError("cannot read pack file: " + path);
    }
    if (in.peek() != std::char_traits<char>::eof()) {
        throw PackError("pack file changed while reading or has trailing bytes: " +
                        path);
    }
    return bytes;
}

std::vector<std::uint8_t>
buildPackByIndex(std::span<const PackDataEntry> entries,
                 std::uint32_t initialEntryIndex) {
    if (entries.empty() || entries.size() > kPackMaxEntries) {
        throw PackError("pack entry count must be 1..4096");
    }
    if (initialEntryIndex >= entries.size()) {
        throw PackError("initial entry index is out of range");
    }

    struct BuiltEntry {
        std::string_view path;
        std::span<const std::uint8_t> data;
        MimeId mime = MimeId::Invalid;
        std::uint32_t crc = 0;
        std::uint64_t offset = 0;
    };
    std::vector<BuiltEntry> built;
    built.reserve(entries.size());
    for (const PackDataEntry &input : entries) {
        if (!isValidAssetPath(input.path)) {
            throw PackError("invalid canonical asset path: " + input.path);
        }
        if (input.path == kManifestFileName) {
            throw PackError("manifest webframe.json must not be packed as an asset");
        }
        if (input.data.size() > kPackMaxFileSize) {
            throw PackError("asset exceeds the 64 MiB pack cap: " + input.path);
        }
        if (!input.data.empty() && input.data.data() == nullptr) {
            throw PackError("asset data pointer is null: " + input.path);
        }
        const MimeId mime = mimeIdForPath(input.path);
        if (mime == MimeId::Invalid) {
            throw PackError("unsupported asset extension: " + input.path);
        }
        if (!hasValidSignature(mime, input.data)) {
            throw PackError("asset content does not match its format: " +
                            input.path);
        }
        built.push_back(BuiltEntry{input.path, input.data, mime,
                                   crc32(input.data), 0});
    }

    std::sort(built.begin(), built.end(),
              [](const BuiltEntry &a, const BuiltEntry &b) {
                  return a.path < b.path;
              });
    for (std::size_t i = 1; i < built.size(); ++i) {
        if (built[i - 1].path == built[i].path) {
            throw PackError("duplicate asset path: " +
                            std::string(built[i].path));
        }
    }
    std::uint64_t directorySize = 0;
    for (const BuiltEntry &entry : built) {
        directorySize += kPackRecordHeaderSize + entry.path.size();
        if (kPackHeaderSize + directorySize > kPackMaxFileSize) {
            throw PackError("pack directory exceeds the 64 MiB cap");
        }
    }
    const std::uint64_t payloadOffset64 =
        alignUp16(kPackHeaderSize + directorySize);
    if (payloadOffset64 > kPackMaxFileSize ||
        payloadOffset64 > std::numeric_limits<std::uint32_t>::max()) {
        throw PackError("pack payload offset exceeds limits");
    }
    const std::uint32_t payloadOffset =
        static_cast<std::uint32_t>(payloadOffset64);

    std::uint64_t offset = payloadOffset64;
    std::uint64_t fileSize = 0;
    for (std::size_t i = 0; i < built.size(); ++i) {
        built[i].offset = offset;
        const std::uint64_t end = offset + built[i].data.size();
        if (end > kPackMaxFileSize) {
            throw PackError("pack exceeds the 64 MiB file size cap");
        }
        if (i + 1 < built.size()) {
            offset = alignUp16(end);
            if (offset > kPackMaxFileSize) {
                throw PackError("pack exceeds the 64 MiB file size cap");
            }
        } else {
            fileSize = end;
        }
    }
    if (fileSize > kPackMaxFileSize) {
        throw PackError("pack exceeds the 64 MiB file size cap");
    }

    std::vector<std::uint8_t> out(static_cast<std::size_t>(fileSize), 0);
    std::memcpy(out.data(), "NWPK", 4);
    writeLe16(out.data() + 4, kPackVersion);
    writeLe16(out.data() + 6, 0);
    writeLe32(out.data() + 8, static_cast<std::uint32_t>(built.size()));
    writeLe32(out.data() + 12, initialEntryIndex);
    writeLe64(out.data() + 16, fileSize);
    writeLe32(out.data() + 24, payloadOffset);
    writeLe32(out.data() + 28, 0);

    std::size_t cursor = kPackHeaderSize;
    for (const BuiltEntry &entry : built) {
        writeLe16(out.data() + cursor,
                  static_cast<std::uint16_t>(entry.path.size()));
        out[cursor + 2] = static_cast<std::uint8_t>(entry.mime);
        out[cursor + 3] = 0;
        writeLe32(out.data() + cursor + 4,
                  static_cast<std::uint32_t>(entry.offset));
        writeLe32(out.data() + cursor + 8,
                  static_cast<std::uint32_t>(entry.data.size()));
        writeLe32(out.data() + cursor + 12, entry.crc);
        writeLe32(out.data() + cursor + 16, 0);
        std::memcpy(out.data() + cursor + kPackRecordHeaderSize,
                    entry.path.data(), entry.path.size());
        cursor += kPackRecordHeaderSize + entry.path.size();
        if (!entry.data.empty()) {
            std::memcpy(out.data() + entry.offset, entry.data.data(),
                        entry.data.size());
        }
    }
    return out;
}

std::vector<std::uint8_t>
buildPack(std::span<const PackDataEntry> entries,
          std::string_view initialEntryPath) {
    if (!isValidAssetPath(initialEntryPath)) {
        throw PackError("initial entry path is not canonical");
    }
    if (entries.empty() || entries.size() > kPackMaxEntries) {
        throw PackError("pack entry count must be 1..4096");
    }
    /* Determine the sorted directory index for the requested entry. */
    std::vector<std::string_view> sortedPaths;
    sortedPaths.reserve(entries.size());
    bool found = false;
    for (const PackDataEntry &entry : entries) {
        if (entry.path == initialEntryPath) {
            found = true;
        }
        sortedPaths.push_back(entry.path);
    }
    if (!found) {
        throw PackError("initial entry path is not present in the pack");
    }
    std::sort(sortedPaths.begin(), sortedPaths.end());
    for (std::size_t i = 1; i < sortedPaths.size(); ++i) {
        if (sortedPaths[i - 1] == sortedPaths[i]) {
            throw PackError("duplicate asset path: " +
                            std::string(sortedPaths[i]));
        }
    }
    const auto it =
        std::lower_bound(sortedPaths.begin(), sortedPaths.end(), initialEntryPath);
    const auto index =
        static_cast<std::uint32_t>(std::distance(sortedPaths.begin(), it));
    return buildPackByIndex(entries, index);
}

} // namespace nifeweb
