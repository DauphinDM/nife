#include "manifest.hpp"

#include "nifeweb_pack.h"

#include <cstdint>
#include <fstream>
#include <limits>
#include <span>
#include <system_error>
#include <utility>

namespace nifewebpack {
namespace {

namespace fs = std::filesystem;

constexpr std::size_t kMaxNameBytes = 64;
constexpr int kMinDimension = 1;
constexpr int kMaxDimension = 16384;

bool isDigit(char c) {
    return c >= '0' && c <= '9';
}

bool isAlpha(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

void appendUtf8(std::string& out, std::uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

class Parser {
  public:
    explicit Parser(std::string_view input) : input_(input) {}

    bool parse(Manifest& out, std::string& error) {
        skipWhitespace();
        if (peek() != '{') {
            return fail("manifest must be a JSON object");
        }
        ++pos_;
        bool seenName = false;
        bool seenEntry = false;
        bool seenWidth = false;
        bool seenHeight = false;
        bool first = true;
        while (true) {
            skipWhitespace();
            if (first && peek() == '}') {
                ++pos_;
                break;
            }
            first = false;
            if (peek() != '"') {
                error_ = "expected a string key in manifest object";
                return finish(error);
            }
            std::string key;
            if (!parseString(key)) {
                return finish(error);
            }
            skipWhitespace();
            if (peek() != ':') {
                error_ = "expected ':' after manifest key";
                return finish(error);
            }
            ++pos_;
            skipWhitespace();
            if (peek() == '{' || peek() == '[') {
                error_ = "nested values are not allowed in the flat manifest";
                return finish(error);
            }
            if (key == "name") {
                if (seenName) {
                    error_ = "duplicate manifest key 'name'";
                    return finish(error);
                }
                seenName = true;
                if (peek() != '"' || !parseString(out.name)) {
                    if (error_.empty()) error_ = "manifest key 'name' must be a string";
                    return finish(error);
                }
            } else if (key == "entry") {
                if (seenEntry) {
                    error_ = "duplicate manifest key 'entry'";
                    return finish(error);
                }
                seenEntry = true;
                if (peek() != '"' || !parseString(out.entry)) {
                    if (error_.empty()) error_ = "manifest key 'entry' must be a string";
                    return finish(error);
                }
            } else if (key == "width") {
                if (seenWidth) {
                    error_ = "duplicate manifest key 'width'";
                    return finish(error);
                }
                seenWidth = true;
                if (!parseDimension("width", out.width)) {
                    return finish(error);
                }
            } else if (key == "height") {
                if (seenHeight) {
                    error_ = "duplicate manifest key 'height'";
                    return finish(error);
                }
                seenHeight = true;
                if (!parseDimension("height", out.height)) {
                    return finish(error);
                }
            } else {
                error_ = "unknown manifest key '" + escapeJsonString(key) + "'";
                return finish(error);
            }
            skipWhitespace();
            if (peek() == ',') {
                ++pos_;
                skipWhitespace();
                if (peek() == '}') {
                    error_ = "trailing comma in manifest object";
                    return finish(error);
                }
                continue;
            }
            if (peek() == '}') {
                ++pos_;
                break;
            }
            error_ = "expected ',' or '}' after manifest value";
            return finish(error);
        }
        skipWhitespace();
        if (pos_ != input_.size()) {
            error_ = "trailing data after manifest JSON object";
            return finish(error);
        }
        if (!seenName) {
            error_ = "missing required manifest key 'name'";
            return finish(error);
        }
        if (!seenEntry) {
            error_ = "missing required manifest key 'entry'";
            return finish(error);
        }
        if (!seenWidth) {
            error_ = "missing required manifest key 'width'";
            return finish(error);
        }
        if (!seenHeight) {
            error_ = "missing required manifest key 'height'";
            return finish(error);
        }
        if (!isValidDisplayName(out.name, error_)) {
            return finish(error);
        }
        if (!nifeweb::isValidAssetPath(out.entry)) {
            error_ = "manifest key 'entry' must be a canonical relative asset path";
            return finish(error);
        }
        if (nifeweb::mimeIdForPath(out.entry) != nifeweb::MimeId::Html) {
            error_ = "manifest key 'entry' must name an .html asset";
            return finish(error);
        }
        return true;
    }

  private:
    bool fail(std::string message) {
        error_ = std::move(message);
        return false;
    }

    bool finish(std::string& error) {
        error = error_;
        return false;
    }

    char peek() const {
        return pos_ < input_.size() ? input_[pos_] : '\0';
    }

    void skipWhitespace() {
        while (pos_ < input_.size()) {
            const char c = input_[pos_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool parseHex4(std::uint32_t& value) {
        if (pos_ + 4 > input_.size()) {
            error_ = "truncated \\u escape in manifest string";
            return false;
        }
        value = 0;
        for (int i = 0; i < 4; ++i) {
            const int digit = hexValue(input_[pos_ + static_cast<std::size_t>(i)]);
            if (digit < 0) {
                error_ = "invalid \\u escape in manifest string";
                return false;
            }
            value = (value << 4) | static_cast<std::uint32_t>(digit);
        }
        pos_ += 4;
        return true;
    }

    bool parseString(std::string& out) {
        if (pos_ >= input_.size() || input_[pos_] != '"') {
            error_ = "expected a JSON string";
            return false;
        }
        ++pos_;
        out.clear();
        while (pos_ < input_.size()) {
            const unsigned char c = static_cast<unsigned char>(input_[pos_++]);
            if (c == '"') {
                return true;
            }
            if (c < 0x20) {
                error_ = "unescaped control character in manifest string";
                return false;
            }
            if (c != '\\') {
                out.push_back(static_cast<char>(c));
                continue;
            }
            if (pos_ >= input_.size()) {
                error_ = "unterminated escape in manifest string";
                return false;
            }
            const char esc = input_[pos_++];
            switch (esc) {
            case '"':
                out.push_back('"');
                break;
            case '\\':
                out.push_back('\\');
                break;
            case '/':
                out.push_back('/');
                break;
            case 'b':
                out.push_back('\b');
                break;
            case 'f':
                out.push_back('\f');
                break;
            case 'n':
                out.push_back('\n');
                break;
            case 'r':
                out.push_back('\r');
                break;
            case 't':
                out.push_back('\t');
                break;
            case 'u': {
                std::uint32_t cp = 0;
                if (!parseHex4(cp)) {
                    return false;
                }
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    if (pos_ + 2 > input_.size() || input_[pos_] != '\\' ||
                        input_[pos_ + 1] != 'u') {
                        error_ = "unpaired high surrogate in manifest string";
                        return false;
                    }
                    pos_ += 2;
                    std::uint32_t low = 0;
                    if (!parseHex4(low)) {
                        return false;
                    }
                    if (low < 0xDC00 || low > 0xDFFF) {
                        error_ = "invalid low surrogate in manifest string";
                        return false;
                    }
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    error_ = "unpaired low surrogate in manifest string";
                    return false;
                }
                appendUtf8(out, cp);
                break;
            }
            default:
                error_ = "invalid escape in manifest string";
                return false;
            }
        }
        error_ = "unterminated JSON string in manifest";
        return false;
    }

    bool parseDimension(const char* key, int& out) {
        const std::size_t start = pos_;
        bool negative = false;
        if (peek() == '-') {
            negative = true;
            ++pos_;
        }
        if (!isDigit(peek())) {
            error_ = std::string("manifest key '") + key +
                     "' must be an integer 1..16384";
            return false;
        }
        if (peek() == '0') {
            ++pos_;
            if (isDigit(peek())) {
                error_ = std::string("manifest key '") + key +
                         "' has an integer with a leading zero";
                return false;
            }
        } else {
            while (isDigit(peek())) {
                ++pos_;
            }
        }
        if (peek() == '.' || peek() == 'e' || peek() == 'E') {
            error_ = std::string("manifest key '") + key +
                     "' must be an integer without fraction or exponent";
            return false;
        }
        if (pos_ < input_.size() &&
            (isAlpha(input_[pos_]) || input_[pos_] == '_')) {
            error_ = std::string("manifest key '") + key + "' has an invalid number";
            return false;
        }
        std::uint32_t magnitude = 0;
        for (std::size_t i = start + (negative ? 1 : 0); i < pos_; ++i) {
            const std::uint32_t digit = static_cast<std::uint32_t>(input_[i] - '0');
            if (magnitude <= 1000000u) {
                magnitude = magnitude * 10u + digit;
            }
        }
        if (negative || magnitude < static_cast<std::uint32_t>(kMinDimension) ||
            magnitude > static_cast<std::uint32_t>(kMaxDimension)) {
            error_ = std::string("manifest key '") + key +
                     "' must be an integer 1..16384";
            return false;
        }
        out = static_cast<int>(magnitude);
        return true;
    }

    std::string_view input_;
    std::size_t pos_ = 0;
    std::string error_;
};

}

bool isValidDisplayName(std::string_view name, std::string& error) {
    if (name.empty() || name.size() > kMaxNameBytes) {
        error = "name must be 1..64 bytes";
        return false;
    }
    const auto* raw = reinterpret_cast<const std::uint8_t*>(name.data());
    if (!nifeweb::isValidUtf8NoNul(std::span<const std::uint8_t>(raw, name.size()))) {
        error = "name must be valid UTF-8 without NUL";
        return false;
    }
    std::size_t i = 0;
    while (i < name.size()) {
        const unsigned char c = static_cast<unsigned char>(name[i]);
        std::uint32_t cp = 0;
        std::size_t length = 0;
        if (c < 0x80) {
            cp = c;
            length = 1;
        } else if ((c & 0xE0) == 0xC0) {
            cp = c & 0x1F;
            length = 2;
        } else if ((c & 0xF0) == 0xE0) {
            cp = c & 0x0F;
            length = 3;
        } else {
            cp = c & 0x07;
            length = 4;
        }
        for (std::size_t j = 1; j < length; ++j) {
            cp = (cp << 6) | (static_cast<unsigned char>(name[i + j]) & 0x3F);
        }
        if (cp <= 0x1F || (cp >= 0x7F && cp <= 0x9F)) {
            error = "name must contain printable UTF-8 only";
            return false;
        }
        i += length;
    }
    return true;
}

bool parseManifest(std::string_view bytes, Manifest& out, std::string& error) {
    if (bytes.size() > nifeweb::kManifestMaxBytes) {
        error = "manifest exceeds the 4096-byte cap";
        return false;
    }
    if (bytes.size() >= 3 &&
        static_cast<unsigned char>(bytes[0]) == 0xEF &&
        static_cast<unsigned char>(bytes[1]) == 0xBB &&
        static_cast<unsigned char>(bytes[2]) == 0xBF) {
        error = "manifest must not start with a UTF-8 BOM";
        return false;
    }
    const auto* raw = reinterpret_cast<const std::uint8_t*>(bytes.data());
    if (!nifeweb::isValidUtf8NoNul(std::span<const std::uint8_t>(raw, bytes.size()))) {
        error = "manifest must be valid UTF-8 without NUL";
        return false;
    }
    Manifest parsed;
    Parser parser(bytes);
    if (!parser.parse(parsed, error)) {
        return false;
    }
    out = std::move(parsed);
    return true;
}

bool loadManifestFile(const fs::path& path, Manifest& out, std::string& error) {
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(path, ec);
    if (ec) {
        error = "cannot inspect manifest '" + path.string() + "': " + ec.message();
        return false;
    }
    if (status.type() == fs::file_type::not_found) {
        error = "missing manifest '" + path.string() + "'";
        return false;
    }
    if (fs::is_symlink(status)) {
        error = "manifest must not be a symlink: " + path.string();
        return false;
    }
    if (!fs::is_regular_file(status)) {
        error = "manifest must be a regular file: " + path.string();
        return false;
    }
    const std::uintmax_t size = fs::file_size(path, ec);
    if (ec) {
        error = "cannot size manifest '" + path.string() + "': " + ec.message();
        return false;
    }
    if (size > nifeweb::kManifestMaxBytes) {
        error = "manifest exceeds the 4096-byte cap";
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "cannot open manifest '" + path.string() + "'";
        return false;
    }
    char buffer[nifeweb::kManifestMaxBytes + 1];
    in.read(buffer, static_cast<std::streamsize>(sizeof buffer));
    const std::streamsize got = in.gcount();
    if (in.bad()) {
        error = "cannot read manifest '" + path.string() + "'";
        return false;
    }
    if (got > static_cast<std::streamsize>(nifeweb::kManifestMaxBytes)) {
        error = "manifest exceeds the 4096-byte cap";
        return false;
    }
    std::string bytes(buffer, static_cast<std::size_t>(got));
    if (!parseManifest(bytes, out, error)) {
        error = "webframe.json: " + error;
        return false;
    }
    return true;
}

std::string escapeJsonString(std::string_view text) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(text.size() + 8);
    for (unsigned char c : text) {
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\b':
            out += "\\b";
            break;
        case '\f':
            out += "\\f";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (c < 0x20) {
                out += "\\u00";
                out.push_back(kHex[(c >> 4) & 0x0F]);
                out.push_back(kHex[c & 0x0F]);
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    return out;
}

}
