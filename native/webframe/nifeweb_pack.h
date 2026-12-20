/*
 * Nife.WebFrame deterministic read-only asset pack codec (NWPK version 1).
 *
 * Shared by the native helper and the nifeweb-pack tooling. This header and
 * implementation have no GTK/WebKit dependency and are portable C++20.
 */
#ifndef NIFEWEB_PACK_H
#define NIFEWEB_PACK_H

#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace nifeweb {

inline constexpr std::uint16_t kPackVersion = 1;
inline constexpr std::size_t kPackHeaderSize = 32;
inline constexpr std::size_t kPackRecordHeaderSize = 20;
inline constexpr std::uint32_t kPackMaxEntries = 4096;
inline constexpr std::uint64_t kPackMaxFileSize = 64ull * 1024ull * 1024ull;
inline constexpr std::size_t kPackMaxPathBytes = 512;
inline constexpr std::size_t kManifestMaxBytes = 4096;
inline constexpr std::uint32_t kPackAlignment = 16;
inline constexpr std::string_view kManifestFileName = "webframe.json";

/* MIME allowlist IDs stored in each directory record (0 is invalid). */
enum class MimeId : std::uint8_t {
    Invalid = 0,
    Html = 1,
    Css = 2,
    JavaScript = 3,
    Json = 4,
    Svg = 5,
    Png = 6,
    Jpeg = 7,
};

/* Content-Type value for an allowlisted MIME id, or nullptr if invalid. */
const char *mimeType(MimeId id) noexcept;

/* True for allowlisted text formats (UTF-8, no NUL required). */
bool isTextMime(MimeId id) noexcept;

/* Map a canonical path's extension to its required MIME id (Invalid if unknown). */
MimeId mimeIdForPath(std::string_view path) noexcept;

/* Canonical path character check: [A-Za-z0-9._/-]. */
bool isValidPathByte(unsigned char c) noexcept;

/*
 * Canonical asset path: 1..512 bytes, ASCII [A-Za-z0-9._/-], no leading or
 * trailing '/', no empty/"."/".." segments, no backslash/colon/NUL, and not
 * the manifest filename "webframe.json".
 */
bool isValidAssetPath(std::string_view path) noexcept;

/* Strict UTF-8 (no overlongs/surrogates/out-of-range) with no NUL bytes. */
bool isValidUtf8NoNul(std::span<const std::uint8_t> data) noexcept;

/* Format signature check (PNG/JPEG) or UTF-8/no-NUL check (text formats). */
bool hasValidSignature(MimeId id, std::span<const std::uint8_t> data) noexcept;

/* IEEE CRC32 (same polynomial as zlib). */
std::uint32_t crc32(std::span<const std::uint8_t> data) noexcept;

struct PackEntry {
    std::string_view path; /* view into the validated pack bytes */
    MimeId mime = MimeId::Invalid;
    std::uint32_t dataOffset = 0;
    std::uint32_t dataSize = 0;
    std::uint32_t crc32 = 0;
};

class PackError : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};

struct PackValidateOptions {
    bool verifyCrc = true;
    bool verifyContent = true;
};

struct PackView {
    std::span<const std::uint8_t> bytes;
    std::uint32_t entryCount = 0;
    std::uint32_t entryIndex = 0;
    std::uint32_t payloadOffset = 0;
    std::vector<PackEntry> entries;

    /* Binary search over the canonically sorted directory; nullptr if absent. */
    const PackEntry *find(std::string_view path) const noexcept;

    /* Validated read-only span for an entry; empty if out of bounds. */
    std::span<const std::uint8_t> entryBytes(const PackEntry &entry) const noexcept;

    bool verifyEntryCrc(const PackEntry &entry) const noexcept;
};

/*
 * Validate an in-memory NWPK v1 pack: header, directory, caps, canonical
 * paths, sorted uniqueness, MIME/extension match, exact align-16 layout,
 * zero padding, no trailing bytes, CRC32 and content format checks.
 * Throws PackError with a specific message on any violation.
 */
PackView parsePack(std::span<const std::uint8_t> bytes,
                   const PackValidateOptions &options = {});

/*
 * Portable read-only file load helper (for tooling): rejects symlinks,
 * non-regular files, wrong size/trailing bytes, and files over the 64 MiB
 * cap. The returned bytes still need parsePack() validation.
 */
std::vector<std::uint8_t> readPackFileBytes(const std::string &path);

/*
 * Entry input for the deterministic writer. The MIME id is derived from the
 * path extension and validated content (UTF-8/no-NUL for text, signatures
 * for PNG/JPEG); CRC32 is computed by the writer.
 */
struct PackDataEntry {
    std::string path;
    std::span<const std::uint8_t> data;
};

/*
 * Build a deterministic NWPK v1 image: entries sorted strictly by path
 * bytes, duplicate/unknown/unsafe paths rejected, 16-byte aligned zero
 * padding, payload in directory order, no compression, no trailing bytes.
 * initialEntryPath must name one of the entries; its sorted index is stored
 * in the header entry_index field.
 */
std::vector<std::uint8_t>
buildPack(std::span<const PackDataEntry> entries,
          std::string_view initialEntryPath);

/* Same writer with an explicit sorted entry index (0 <= index < count). */
std::vector<std::uint8_t>
buildPackByIndex(std::span<const PackDataEntry> entries,
                 std::uint32_t initialEntryIndex = 0);

} // namespace nifeweb

#endif /* NIFEWEB_PACK_H */
