#include "neat_doc.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>
#include <unordered_map>

namespace neatu {
namespace {

bool startsWith(std::string_view text, std::string_view prefix) {
    return text.size() >= prefix.size() && text.substr(0, prefix.size()) == prefix;
}

std::string readFile(const std::string &path, bool &ok) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        ok = false;
        return {};
    }
    std::ostringstream out;
    out << in.rdbuf();
    ok = static_cast<bool>(in) || in.eof();
    return out.str();
}

std::string directoryOf(const std::string &path) {
    const auto slash = path.find_last_of("/\\");
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}


bool isNameChar(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '.' || c == ':';
}

std::string decodeEntities(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '&') {
            out += text[i];
            continue;
        }
        const auto end = text.find(';', i + 1);
        if (end == std::string_view::npos || end - i > 12) {
            out += text[i];
            continue;
        }
        const auto name = text.substr(i + 1, end - i - 1);
        if (name == "amp") out += '&';
        else if (name == "lt") out += '<';
        else if (name == "gt") out += '>';
        else if (name == "quot") out += '"';
        else if (name == "apos" || name == "#39") out += '\'';
        else if (!name.empty() && name[0] == '#') {
            unsigned long value = 0;
            try {
                if (name.size() > 1 && (name[1] == 'x' || name[1] == 'X'))
                    value = std::stoul(std::string(name.substr(2)), nullptr, 16);
                else
                    value = std::stoul(std::string(name.substr(1)), nullptr, 10);
            } catch (...) {
                value = 0;
            }
            if (value > 0 && value <= 0x10FFFF) {
                if (value < 0x80) out += static_cast<char>(value);
                else if (value < 0x800) {
                    out += static_cast<char>(0xC0 | (value >> 6));
                    out += static_cast<char>(0x80 | (value & 0x3F));
                } else if (value < 0x10000) {
                    out += static_cast<char>(0xE0 | (value >> 12));
                    out += static_cast<char>(0x80 | ((value >> 6) & 0x3F));
                    out += static_cast<char>(0x80 | (value & 0x3F));
                } else {
                    out += static_cast<char>(0xF0 | (value >> 18));
                    out += static_cast<char>(0x80 | ((value >> 12) & 0x3F));
                    out += static_cast<char>(0x80 | ((value >> 6) & 0x3F));
                    out += static_cast<char>(0x80 | (value & 0x3F));
                }
            }
        } else {
            out += text.substr(i, end - i + 1);
        }
        i = end;
    }
    return out;
}

void syncDerived(Node &node) {
    node.id = node.getAttr("id");
    node.placeholder = node.getAttr("placeholder");
    node.action = node.getAttr("action");
    node.kind = node.getAttr("kind");
    node.name = node.getAttr("name");
    node.src = node.getAttr("src");
    node.title = node.getAttr("title");
    node.sandbox = node.getAttr("sandbox");
}

class XmlParser {
public:
    XmlParser(std::string_view source, std::string &error) : source_(source), error_(error) {}

    std::unique_ptr<Node> parse() {
        skipMisc();
        if (!consume('<')) return fail("expected root element");
        auto root = parseElement();
        if (root) {
            skipMisc();
            if (pos_ != source_.size()) return fail("unexpected content after root element");
        }
        return root;
    }

private:
    std::string_view source_;
    std::size_t pos_ = 0;
    std::string &error_;

    std::unique_ptr<Node> fail(const std::string &message) {
        if (error_.empty())
            error_ = "XML: " + message + " at offset " + std::to_string(pos_);
        return nullptr;
    }

    void skipSpace() {
        while (pos_ < source_.size() && std::isspace(static_cast<unsigned char>(source_[pos_]))) ++pos_;
    }

    bool consume(char c) {
        if (pos_ < source_.size() && source_[pos_] == c) {
            ++pos_;
            return true;
        }
        return false;
    }

    bool consumeText(std::string_view text) {
        if (source_.substr(pos_, text.size()) == text) {
            pos_ += text.size();
            return true;
        }
        return false;
    }

    void skipMisc() {
        for (;;) {
            skipSpace();
            if (consumeText("<!--")) {
                const auto end = source_.find("-->", pos_);
                pos_ = end == std::string_view::npos ? source_.size() : end + 3;
            } else if (consumeText("<?")) {
                const auto end = source_.find("?>", pos_);
                pos_ = end == std::string_view::npos ? source_.size() : end + 2;
            } else if (consumeText("<!")) {
                const auto end = source_.find('>', pos_);
                pos_ = end == std::string_view::npos ? source_.size() : end + 1;
            } else {
                break;
            }
        }
    }

    std::string parseName() {
        const auto start = pos_;
        while (pos_ < source_.size() && isNameChar(source_[pos_])) ++pos_;
        return std::string(source_.substr(start, pos_ - start));
    }

    std::unique_ptr<Node> parseElement() {
        std::string tag = parseName();
        if (tag.empty()) return fail("element name expected");
        tag = toLower(tag);
        auto node = std::make_unique<Node>();
        node->tag = tag == "webframe" ? "webview" : tag;
        for (;;) {
            skipSpace();
            if (consumeText("/>")) break;
            if (consume('>')) {
                std::string rawText;
                for (;;) {
                    if (pos_ >= source_.size()) return fail("unclosed element <" + tag + ">");
                    if (consumeText("</")) {
                        std::string close = toLower(parseName());
                        skipSpace();
                        if (!consume('>') || close != tag) return fail("mismatched closing tag for <" + tag + ">");
                        break;
                    }
                    if (consumeText("<!--")) {
                        const auto end = source_.find("-->", pos_);
                        pos_ = end == std::string_view::npos ? source_.size() : end + 3;
                        continue;
                    }
                    if (consumeText("<![CDATA[")) {
                        const auto end = source_.find("]]>", pos_);
                        if (end == std::string_view::npos) return fail("unterminated CDATA");
                        rawText.append(source_.substr(pos_, end - pos_));
                        pos_ = end + 3;
                        continue;
                    }
                    if (source_[pos_] == '<') {
                        if (consume('<')) {
                            auto child = parseElement();
                            if (!child) return nullptr;
                            child->parent = node.get();
                            node->children.push_back(std::move(child));
                        }
                        continue;
                    }
                    const auto next = source_.find('<', pos_);
                    const auto end = next == std::string_view::npos ? source_.size() : next;
                    rawText.append(source_.substr(pos_, end - pos_));
                    pos_ = end;
                }
                std::string trimmed = trim(rawText);
                if (!trimmed.empty()) node->text = decodeEntities(trimmed);
                break;
            }
            std::string attr = parseName();
            if (attr.empty()) return fail("attribute name expected");
            skipSpace();
            if (!consume('=')) return fail("expected '=' after attribute " + attr);
            skipSpace();
            if (pos_ >= source_.size() || (source_[pos_] != '"' && source_[pos_] != '\''))
                return fail("quoted attribute value expected");
            const char quote = source_[pos_++];
            const auto start = pos_;
            while (pos_ < source_.size() && source_[pos_] != quote) ++pos_;
            if (pos_ >= source_.size()) return fail("unterminated attribute value");
            std::string value = decodeEntities(source_.substr(start, pos_ - start));
            ++pos_;
            node->attrs.emplace_back(toLower(attr), std::move(value));
        }
        syncDerived(*node);
        return node;
    }
};

// ---- JSON helpers ----

struct Json {
    enum class Kind { Null, Bool, Number, String, Array, Object };
    Kind kind = Kind::Null;
    bool boolean = false;
    double number = 0.0;
    std::string string;
    std::vector<Json> array;
    std::map<std::string, Json> object;
};

class JsonParser {
public:
    explicit JsonParser(std::string_view text) : text_(text) {}

    bool parse(Json &out) {
        skip();
        if (!parseValue(out, 0)) return false;
        skip();
        return pos_ == text_.size();
    }

private:
    std::string_view text_;
    std::size_t pos_ = 0;

    void skip() {
        while (pos_ < text_.size() && std::isspace(static_cast<unsigned char>(text_[pos_]))) ++pos_;
    }

    bool parseString(std::string &out) {
        if (pos_ >= text_.size() || text_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < text_.size()) {
            char ch = text_[pos_++];
            if (ch == '"') return true;
            if (ch == '\\') {
                if (pos_ >= text_.size()) return false;
                char esc = text_[pos_++];
                switch (esc) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    if (pos_ + 4 > text_.size()) return false;
                    unsigned long value = 0;
                    for (int i = 0; i < 4; ++i) {
                        char h = text_[pos_++];
                        value <<= 4;
                        if (h >= '0' && h <= '9') value |= static_cast<unsigned long>(h - '0');
                        else if (h >= 'a' && h <= 'f') value |= static_cast<unsigned long>(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') value |= static_cast<unsigned long>(h - 'A' + 10);
                        else return false;
                    }
                    if (value < 0x80) out += static_cast<char>(value);
                    else if (value < 0x800) {
                        out += static_cast<char>(0xC0 | (value >> 6));
                        out += static_cast<char>(0x80 | (value & 0x3F));
                    } else {
                        out += static_cast<char>(0xE0 | (value >> 12));
                        out += static_cast<char>(0x80 | ((value >> 6) & 0x3F));
                        out += static_cast<char>(0x80 | (value & 0x3F));
                    }
                    break;
                }
                default: return false;
                }
            } else {
                out += ch;
            }
        }
        return false;
    }

    bool parseValue(Json &out, int depth) {
        if (depth > 16) return false;
        skip();
        if (pos_ >= text_.size()) return false;
        char ch = text_[pos_];
        if (ch == '"') {
            out.kind = Json::Kind::String;
            return parseString(out.string);
        }
        if (ch == '{') {
            ++pos_;
            out.kind = Json::Kind::Object;
            skip();
            if (pos_ < text_.size() && text_[pos_] == '}') { ++pos_; return true; }
            for (;;) {
                skip();
                std::string key;
                if (!parseString(key)) return false;
                skip();
                if (pos_ >= text_.size() || text_[pos_] != ':') return false;
                ++pos_;
                Json value;
                if (!parseValue(value, depth + 1)) return false;
                out.object[std::move(key)] = std::move(value);
                skip();
                if (pos_ < text_.size() && text_[pos_] == ',') { ++pos_; continue; }
                if (pos_ < text_.size() && text_[pos_] == '}') { ++pos_; return true; }
                return false;
            }
        }
        if (ch == '[') {
            ++pos_;
            out.kind = Json::Kind::Array;
            skip();
            if (pos_ < text_.size() && text_[pos_] == ']') { ++pos_; return true; }
            for (;;) {
                Json value;
                if (!parseValue(value, depth + 1)) return false;
                out.array.push_back(std::move(value));
                skip();
                if (pos_ < text_.size() && text_[pos_] == ',') { ++pos_; continue; }
                if (pos_ < text_.size() && text_[pos_] == ']') { ++pos_; return true; }
                return false;
            }
        }
        if (text_.substr(pos_, 4) == "true") {
            pos_ += 4;
            out.kind = Json::Kind::Bool;
            out.boolean = true;
            return true;
        }
        if (text_.substr(pos_, 5) == "false") {
            pos_ += 5;
            out.kind = Json::Kind::Bool;
            out.boolean = false;
            return true;
        }
        if (text_.substr(pos_, 4) == "null") {
            pos_ += 4;
            out.kind = Json::Kind::Null;
            return true;
        }
        const auto start = pos_;
        if (text_[pos_] == '-') ++pos_;
        while (pos_ < text_.size() && (std::isdigit(static_cast<unsigned char>(text_[pos_])) ||
                                       text_[pos_] == '.' || text_[pos_] == 'e' || text_[pos_] == 'E' ||
                                       text_[pos_] == '+' || text_[pos_] == '-')) ++pos_;
        if (pos_ == start) return false;
        out.kind = Json::Kind::Number;
        try {
            out.number = std::stod(std::string(text_.substr(start, pos_ - start)));
        } catch (...) {
            return false;
        }
        return true;
    }
};

// ---- CSS helpers ----

std::string stripComments(const std::string &text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size();) {
        if (i + 1 < text.size() && text[i] == '/' && text[i + 1] == '*') {
            i += 2;
            while (i + 1 < text.size() && !(text[i] == '*' && text[i + 1] == '/')) ++i;
            i = std::min(text.size(), i + 2);
        } else {
            out += text[i++];
        }
    }
    return out;
}

std::vector<std::string> splitWhitespace(std::string_view text) {
    std::vector<std::string> out;
    std::size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i]))) ++i;
        const auto start = i;
        while (i < text.size() && !std::isspace(static_cast<unsigned char>(text[i]))) ++i;
        if (i > start) out.emplace_back(text.substr(start, i - start));
    }
    return out;
}

std::vector<std::string> splitChar(std::string_view text, char sep) {
    std::vector<std::string> out;
    std::size_t start = 0;
    int depth = 0;
    for (std::size_t i = 0; i <= text.size(); ++i) {
        char ch = i < text.size() ? text[i] : sep;
        if (ch == '(' || ch == '[') ++depth;
        else if ((ch == ')' || ch == ']') && depth > 0) --depth;
        if ((ch == sep && depth == 0) || i == text.size()) {
            out.push_back(trim(text.substr(start, i - start)));
            start = i + 1;
        }
    }
    return out;
}

bool parseNumber(std::string_view text, double &out) {
    std::string value = trim(text);
    if (value.empty()) return false;
    char *end = nullptr;
    out = std::strtod(value.c_str(), &end);
    return end != value.c_str() && *end == '\0' && std::isfinite(out);
}

bool parseLength(std::string_view text, int &out, int percent_ref = -1) {
    std::string value = trim(text);
    if (value.empty() || value == "auto") return false;
    std::string lower = toLower(value);
    double factor = 1.0;
    std::string number = lower;
    bool percent = false;
    if (lower.size() > 2 && lower.substr(lower.size() - 2) == "px") number = lower.substr(0, lower.size() - 2);
    else if (lower.size() > 2 && lower.substr(lower.size() - 2) == "pt") { number = lower.substr(0, lower.size() - 2); factor = 4.0 / 3.0; }
    else if (lower.size() > 2 && lower.substr(lower.size() - 2) == "em") { number = lower.substr(0, lower.size() - 2); factor = 14.0; }
    else if (lower.size() > 1 && lower.back() == '%') { number = lower.substr(0, lower.size() - 1); percent = true; }
    double parsed = 0.0;
    if (!parseNumber(number, parsed)) return false;
    if (percent) {
        if (percent_ref < 0) return false;
        parsed = parsed * static_cast<double>(percent_ref) / 100.0;
    }
    out = static_cast<int>(std::lround(parsed * factor));
    return true;
}

std::string parseColor(std::string_view text) {
    static const std::map<std::string, std::string> named = {
        {"black", "#000000"}, {"white", "#ffffff"}, {"red", "#ff0000"}, {"green", "#008000"},
        {"blue", "#0000ff"}, {"yellow", "#ffff00"}, {"gray", "#808080"}, {"grey", "#808080"},
        {"transparent", "transparent"}, {"orange", "#ffa500"}, {"purple", "#800080"},
        {"silver", "#c0c0c0"}, {"navy", "#000080"}, {"teal", "#008080"}, {"maroon", "#800000"},
    };
    std::string value = toLower(trim(text));
    if (value.empty()) return {};
    auto it = named.find(value);
    if (it != named.end()) return it->second;
    if (value[0] == '#') {
        std::string hex = value.substr(1);
        if (hex.size() == 3 || hex.size() == 4) {
            std::string expanded;
            for (int i = 0; i < 3; ++i) expanded += hex[static_cast<std::size_t>(i)];
            hex = expanded;
        }
        if (hex.size() >= 6) {
            for (int i = 0; i < 6; ++i) {
                if (!std::isxdigit(static_cast<unsigned char>(hex[static_cast<std::size_t>(i)]))) return {};
            }
            return "#" + hex.substr(0, 6);
        }
        return {};
    }
    if (startsWith(value, "rgb(") || startsWith(value, "rgba(")) {
        const auto open = value.find('(');
        const auto close = value.rfind(')');
        if (open == std::string::npos || close == std::string::npos || close <= open) return {};
        auto parts = splitChar(value.substr(open + 1, close - open - 1), ',');
        if (parts.size() < 3) return {};
        int channels[3] = {0, 0, 0};
        for (int i = 0; i < 3; ++i) {
            double v = 0.0;
            if (!parseNumber(parts[static_cast<std::size_t>(i)], v)) return {};
            channels[i] = std::clamp(static_cast<int>(std::lround(v)), 0, 255);
        }
        static const char *digits = "0123456789abcdef";
        std::string out = "#";
        for (int channel : channels) {
            out += digits[(channel >> 4) & 0xF];
            out += digits[channel & 0xF];
        }
        return out;
    }
    return {};
}

std::string resolveVarsImpl(std::string value, const std::map<std::string, std::string> &vars,
                            std::set<std::string> &active, int depth) {
    if (depth > 8) return value;
    for (int step = 0; step < 64; ++step) {
        const auto pos = value.find("var(");
        if (pos == std::string::npos) break;
        int nesting = 0;
        std::size_t end = std::string::npos;
        for (std::size_t i = pos + 4; i < value.size(); ++i) {
            if (value[i] == '(') ++nesting;
            else if (value[i] == ')') {
                if (nesting == 0) { end = i; break; }
                --nesting;
            }
        }
        if (end == std::string::npos) break;
        std::string inside = trim(value.substr(pos + 4, end - pos - 4));
        std::string name = inside;
        std::string fallback;
        bool hasFallback = false;
        int parens = 0;
        for (std::size_t i = 0; i < inside.size(); ++i) {
            if (inside[i] == '(') ++parens;
            else if (inside[i] == ')') --parens;
            else if (inside[i] == ',' && parens == 0) {
                name = trim(inside.substr(0, i));
                fallback = trim(inside.substr(i + 1));
                hasFallback = true;
                break;
            }
        }
        std::string replacement;
        auto it = vars.find(name);
        if (it != vars.end() && !active.count(name)) {
            active.insert(name);
            replacement = resolveVarsImpl(it->second, vars, active, depth + 1);
            active.erase(name);
        } else if (hasFallback) {
            replacement = resolveVarsImpl(fallback, vars, active, depth + 1);
        } else if (it == vars.end()) {
            replacement.clear();
        }
        if (replacement == value.substr(pos, end - pos + 1)) break;
        value.replace(pos, end - pos + 1, replacement);
    }
    return value;
}

std::string resolveVars(std::string value, const std::map<std::string, std::string> &vars) {
    std::set<std::string> active;
    return resolveVarsImpl(std::move(value), vars, active, 0);
}

bool parseSimpleSelector(std::string token, SimpleSelector &out) {
    token = trim(token);
    if (token.empty()) return false;
    if (token == ":root") {
        out.root_pseudo = true;
        return true;
    }
    if (token == "*") return true;
    if (token.find('[') != std::string::npos) return false;
    if (token.find(':') != std::string::npos) return false;
    std::size_t i = 0;
    if (i < token.size() && token[i] != '.' && token[i] != '#') {
        while (i < token.size() && token[i] != '.' && token[i] != '#') out.tag += token[i++];
    }
    if (out.tag == "*") out.tag.clear();
    while (i < token.size()) {
        const char kind = token[i++];
        const auto start = i;
        while (i < token.size() && token[i] != '.' && token[i] != '#') ++i;
        if (start == i) return false;
        std::string value = token.substr(start, i - start);
        if (kind == '.') out.classes.push_back(std::move(value));
        else if (kind == '#') out.id = std::move(value);
        else return false;
    }
    return !out.tag.empty() || !out.id.empty() || !out.classes.empty();
}

Selector parseSelector(std::string text, int order) {
    Selector selector;
    selector.order = order;
    text = trim(text);
    if (text.empty() || (text.find(':') != std::string::npos && text != ":root")) {
        // Handle :root combined with classes separately.
        if (text.find(":root") == std::string::npos) return {};
        text.erase(0, 5);
        if (!text.empty() && text[0] != '.' && text[0] != '#' && text[0] != ' ') return {};
        text = trim(text);
        if (text.empty()) {
            SimpleSelector simple;
            simple.root_pseudo = true;
            selector.parts.push_back(simple);
            selector.specificity = 10;
            return selector;
        }
    }
    std::string normalized;
    for (char ch : text) normalized += ch == '>' ? ' ' : ch;
    for (const auto &token : splitWhitespace(normalized)) {
        if (token.find(':') != std::string::npos && token != ":root") return {};
        SimpleSelector simple;
        if (!parseSimpleSelector(token, simple)) return {};
        selector.specificity += simple.id.empty() ? 0 : 100;
        selector.specificity += static_cast<int>(simple.classes.size()) * 10;
        selector.specificity += simple.tag.empty() && !simple.root_pseudo ? 0 : 1;
        if (simple.root_pseudo) selector.specificity = std::max(selector.specificity, 10);
        selector.parts.push_back(std::move(simple));
    }
    if (selector.parts.empty()) selector.specificity = 0;
    return selector;
}

std::vector<CssRule> parseCss(const std::string &css) {
    std::vector<CssRule> rules;
    std::string text = stripComments(css);
    std::size_t pos = 0;
    int order = 0;
    while (pos < text.size()) {
        while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) ++pos;
        if (pos >= text.size()) break;
        if (text[pos] == '@') {
            const auto open = text.find('{', pos);
            const auto semi = text.find(';', pos);
            if (semi != std::string::npos && (open == std::string::npos || semi < open)) {
                pos = semi + 1;
                continue;
            }
            if (open == std::string::npos) break;
            int depth = 1;
            std::size_t i = open + 1;
            while (i < text.size() && depth > 0) {
                if (text[i] == '{') ++depth;
                else if (text[i] == '}') --depth;
                ++i;
            }
            pos = i;
            continue;
        }
        const auto open = text.find('{', pos);
        if (open == std::string::npos) break;
        const auto close = text.find('}', open + 1);
        if (close == std::string::npos) break;
        const std::string selectorText = text.substr(pos, open - pos);
        CssRule rule;
        for (const auto &piece : splitChar(selectorText, ',')) {
            Selector selector = parseSelector(piece, order);
            if (!selector.parts.empty()) rule.selectors.push_back(std::move(selector));
        }
        const std::string block = text.substr(open + 1, close - open - 1);
        for (const auto &decl : splitChar(block, ';')) {
            const auto colon = decl.find(':');
            if (colon == std::string::npos) continue;
            Declaration d;
            d.prop = toLower(trim(decl.substr(0, colon)));
            d.value = trim(decl.substr(colon + 1));
            if (d.prop.empty() || d.value.empty()) continue;
            if (!d.prop.empty() && d.prop.back() == '!') {
                // ignore trailing !important text
            }
            rule.decls.push_back(std::move(d));
        }
        if (!rule.selectors.empty() && !rule.decls.empty()) rules.push_back(std::move(rule));
        ++order;
        pos = close + 1;
    }
    return rules;
}

std::string stripImportant(std::string value) {
    const auto pos = toLower(value).find("!important");
    if (pos != std::string::npos) value = trim(value.substr(0, pos));
    return value;
}

bool isTextTag(const std::string &tag) {
    return tag == "text" || tag == "label" || tag == "heading" || tag == "badge";
}


bool isContainerTag(const std::string &tag) {
    return tag == "ui" || tag == "row" || tag == "col" || tag == "panel" || tag == "card" ||
           tag == "grid" || tag == "scroll";
}

void addClassIfMissing(Node &node, const std::string &cls) {
    if (std::find(node.classes.begin(), node.classes.end(), cls) == node.classes.end())
        node.classes.push_back(cls);
}

bool classPresent(const Node &node, const std::string &cls) {
    return std::find(node.classes.begin(), node.classes.end(), cls) != node.classes.end();
}

void buildClasses(Node &node, bool is_root, const std::string &theme) {
    node.classes.clear();
    if (is_root) {
        addClassIfMissing(node, "neat-root");
        addClassIfMissing(node, "neat-theme-" + theme);
    }
    if (node.tag != "ui") addClassIfMissing(node, "neat-" + node.tag);
    if (node.tag == "webview") addClassIfMissing(node, "neat-webview");
    if (node.boolAttr("muted", false)) addClassIfMissing(node, "neat-muted");
    if (node.tag == "button") {
        const std::string kind = node.getAttr("kind", "secondary");
        if (!kind.empty()) addClassIfMissing(node, "neat-button-" + kind);
    }
    if (node.tag == "heading") {
        const int level = std::clamp(node.intAttr("level", 2), 1, 6);
        if (level != 2) addClassIfMissing(node, "neat-heading-" + std::to_string(level));
    }
    for (const auto &cls : splitClasses(node.getAttr("class"))) addClassIfMissing(node, cls);
    for (auto &child : node.children) buildClasses(*child, false, theme);
}

bool simpleMatches(const SimpleSelector &simple, const Node &node, const Node &root) {
    if (simple.root_pseudo) return &node == &root;
    const bool is_root = &node == &root;
    if (!simple.tag.empty()) {
        if (simple.tag == "html" || simple.tag == "body" || simple.tag == "root") {
            if (!is_root) return false;
        } else if (simple.tag == "ui") {
            if (!is_root) return false;
        } else if (node.tag != simple.tag) {
            return false;
        }
    }
    if (!simple.id.empty() && node.id != simple.id) return false;
    for (const auto &cls : simple.classes)
        if (!classPresent(node, cls)) return false;
    return true;
}

bool selectorMatches(const Selector &selector, const Node &node, const Node &root) {
    if (selector.parts.empty()) return false;
    std::size_t part = selector.parts.size();
    const Node *current = &node;
    if (!simpleMatches(selector.parts[part - 1], *current, root)) return false;
    --part;
    while (part > 0) {
        const Node *ancestor = current->parent;
        bool found = false;
        while (ancestor) {
            if (simpleMatches(selector.parts[part - 1], *ancestor, root)) {
                found = true;
                current = ancestor;
                break;
            }
            ancestor = ancestor->parent;
        }
        if (!found) return false;
        --part;
    }
    return true;
}

void collectVars(const Document &doc, std::map<std::string, std::string> &vars) {
    for (const auto &rule : doc.rules) {
        bool matches = false;
        for (const auto &selector : rule.selectors)
            if (doc.root && selectorMatches(selector, *doc.root, *doc.root)) { matches = true; break; }
        if (!matches) continue;
        for (const auto &decl : rule.decls) {
            if (startsWith(decl.prop, "--"))
                vars[decl.prop] = stripImportant(decl.value);
        }
    }
    for (auto &[key, value] : vars) value = resolveVars(value, vars);
}

void parseInsets(std::string value, Insets &target) {
    const auto parts = splitWhitespace(value);
    int values[4] = {0, 0, 0, 0};
    if (parts.empty()) return;
    int count = std::min<int>(4, static_cast<int>(parts.size()));
    for (int i = 0; i < count; ++i) {
        int px = 0;
        if (!parseLength(parts[static_cast<std::size_t>(i)], px)) px = 0;
        values[i] = px;
    }
    if (count == 1) target = {values[0], values[0], values[0], values[0]};
    else if (count == 2) target = {values[0], values[1], values[0], values[1]};
    else if (count == 3) target = {values[0], values[1], values[2], values[1]};
    else target = {values[0], values[1], values[2], values[3]};
}

void applyDeclaration(Style &style, const std::string &prop, std::string value) {
    value = stripImportant(trim(value));
    if (value.empty()) return;
    if (prop == "background" || prop == "background-color") {
        if (startsWith(toLower(value), "linear-gradient") || startsWith(toLower(value), "radial-gradient")) return;
        const std::string color = parseColor(value);
        if (!color.empty()) style.bg = color == "transparent" ? std::string() : color;
        return;
    }
    if (prop == "color") {
        const std::string color = parseColor(value);
        if (!color.empty() && color != "transparent") style.fg = color;
        return;
    }
    if (prop == "border") {
        const auto parts = splitWhitespace(value);
        bool widthSet = false;
        for (const auto &part : parts) {
            const std::string low = toLower(part);
            if (low == "none" || low == "hidden") { style.border_width = 0; widthSet = true; continue; }
            if (low == "solid" || low == "dashed" || low == "dotted") continue;
            int px = 0;
            if (parseLength(part, px)) { style.border_width = std::max(0, px); widthSet = true; continue; }
            const auto color = parseColor(part);
            if (!color.empty()) style.border_color = color;
        }
        (void)widthSet;
        return;
    }
    if (prop == "border-color") {
        const auto color = parseColor(value);
        if (!color.empty()) style.border_color = color;
        return;
    }
    if (prop == "accent-color" || prop == "detail-color") {
        const auto color = parseColor(value);
        if (!color.empty() && color != "transparent") (prop == "accent-color" ? style.accent : style.detail_fg) = color;
        return;
    }
    if (prop == "border-width") {
        int px = 0;
        if (parseLength(value, px)) style.border_width = std::max(0, px);
        return;
    }
    if (prop == "border-radius") {
        const auto first = splitWhitespace(value).front();
        int px = 0;
        if (parseLength(first, px)) style.radius = std::max(0, px);
        return;
    }
    if (prop == "padding" || prop == "padding-top" || prop == "padding-right" ||
        prop == "padding-bottom" || prop == "padding-left") {
        int px = 0;
        if (prop == "padding") parseInsets(value, style.padding);
        else if (parseLength(value, px)) {
            if (prop == "padding-top") style.padding.t = px;
            else if (prop == "padding-right") style.padding.r = px;
            else if (prop == "padding-bottom") style.padding.b = px;
            else style.padding.l = px;
        }
        return;
    }
    if (prop == "margin" || prop == "margin-top" || prop == "margin-right" ||
        prop == "margin-bottom" || prop == "margin-left") {
        int px = 0;
        if (prop == "margin") parseInsets(value, style.margin);
        else if (parseLength(value, px)) {
            if (prop == "margin-top") style.margin.t = px;
            else if (prop == "margin-right") style.margin.r = px;
            else if (prop == "margin-bottom") style.margin.b = px;
            else style.margin.l = px;
        }
        return;
    }
    if (prop == "gap" || prop == "row-gap" || prop == "column-gap") {
        int px = 0;
        if (parseLength(splitWhitespace(value).front(), px)) style.gap = std::max(0, px);
        return;
    }
    if (prop == "flex") {
        const auto parts = splitWhitespace(value);
        if (parts.size() == 1) {
            if (parts[0] == "none") { style.flex_grow = 0; style.flex_shrink = 0; style.has_basis = false; return; }
            double number = 0.0;
            if (parseNumber(parts[0], number)) { style.flex_grow = std::max(0.0, number); style.flex_shrink = 1.0; style.has_basis = false; return; }
            int px = 0;
            if (parseLength(parts[0], px)) { style.has_basis = true; style.basis = px; return; }
        }
        for (std::size_t i = 0; i < parts.size(); ++i) {
            const std::string &part = parts[i];
            if (i == 2) {
                if (part == "auto") { style.has_basis = false; continue; }
                int px = 0;
                if (parseLength(part, px)) { style.has_basis = true; style.basis = px; }
                continue;
            }
            double number = 0.0;
            if (parseNumber(part, number)) {
                if (i == 0) style.flex_grow = std::max(0.0, number);
                else if (i == 1) style.flex_shrink = std::max(0.0, number);
            }
        }
        return;
    }
    if (prop == "flex-grow" || prop == "flex-shrink") {
        double number = 0.0;
        if (parseNumber(value, number)) {
            if (prop == "flex-grow") style.flex_grow = std::max(0.0, number);
            else style.flex_shrink = std::max(0.0, number);
        }
        return;
    }
    if (prop == "flex-basis") {
        if (toLower(value) == "auto") { style.has_basis = false; return; }
        int px = 0;
        if (parseLength(value, px)) { style.has_basis = true; style.basis = px; }
        return;
    }
    if (prop == "flex-direction") {
        const std::string low = toLower(value);
        if (low == "row" || low == "row-reverse") { style.row = true; style.flex_direction_set = true; }
        else if (low == "column" || low == "column-reverse") { style.row = false; style.flex_direction_set = true; }
        return;
    }
    if (prop == "width" || prop == "height" || prop == "min-width" || prop == "min-height" ||
        prop == "max-width" || prop == "max-height") {
        const std::string low = toLower(value);
        if (low == "none") {
            if (prop == "max-width") style.max_w = -1;
            else if (prop == "max-height") style.max_h = -1;
            return;
        }
        int px = 0;
        if (!parseLength(value, px)) return;
        if (prop == "width") { style.width_set = true; style.width = std::max(0, px); }
        else if (prop == "height") { style.height_set = true; style.height = std::max(0, px); }
        else if (prop == "min-width") style.min_w = std::max(0, px);
        else if (prop == "min-height") style.min_h = std::max(0, px);
        else if (prop == "max-width") style.max_w = std::max(0, px);
        else style.max_h = std::max(0, px);
        return;
    }
    if (prop == "font-size") {
        int px = 0;
        if (parseLength(value, px) && px > 0) style.font_size = static_cast<double>(px);
        return;
    }
    if (prop == "font-weight") {
        const std::string low = toLower(value);
        if (low == "bold" || low == "bolder") style.bold = true;
        else if (low == "normal" || low == "lighter") style.bold = false;
        else {
            double number = 0.0;
            if (parseNumber(low, number)) style.bold = number >= 600.0;
        }
        return;
    }
    if (prop == "text-align") {
        const std::string low = toLower(value);
        if (low == "center") style.text_align = 1;
        else if (low == "right" || low == "end") style.text_align = 2;
        else style.text_align = 0;
        return;
    }
    if (prop == "display") {
        const std::string low = toLower(value);
        if (low == "none") style.hidden = true;
        return;
    }
    if (prop == "overflow" || prop == "overflow-y" || prop == "overflow-x") {
        const std::string low = toLower(value);
        if (low == "auto" || low == "scroll") style.scroll = true;
        return;
    }
    if (prop == "align-items" || prop == "align-self") {
        const std::string low = toLower(value);
        if (low == "center") { style.stretch = false; style.align_center = true; }
        else if (low == "flex-start" || low == "start") { style.stretch = false; style.align_center = false; }
        else if (low == "stretch") { style.stretch = true; style.align_center = false; }
        return;
    }
    if (prop == "justify-content") {
        const std::string low = toLower(value);
        style.justify_center = low == "center";
        return;
    }
    if (prop == "opacity") {
        double number = 1.0;
        if (parseNumber(value, number)) style.opacity = std::clamp(static_cast<int>(std::lround(number * 100.0)), 0, 100);
        return;
    }
}

Style defaultStyle(const Node &node, const std::map<std::string, std::string> &vars, bool is_root) {
    Style s;
    auto colorVar = [&](const char *name, const char *fallback) {
        auto it = vars.find(name);
        return it != vars.end() ? parseColor(it->second) : parseColor(fallback);
    };
    const std::string bg = colorVar("--neat-bg", "#151920");
    const std::string surface = colorVar("--neat-surface", "#1e242e");
    const std::string surface2 = colorVar("--neat-surface-2", "#27303c");
    const std::string text = colorVar("--neat-text", "#eef2f7");
    const std::string muted = colorVar("--neat-muted", "#a5b2c2");
    const std::string border = colorVar("--neat-border", "#354151");
    const std::string accent = colorVar("--neat-accent", "#6b9bff");
    const std::string accentText = colorVar("--neat-accent-text", "#ffffff");
    const std::string danger = colorVar("--neat-danger", "#c93a3a");
    s.fg = text;
    s.accent = accent;
    s.accent_fg = accentText;
    s.detail_fg = muted;
    const std::string &tag = node.tag;
    if (is_root || tag == "ui") {
        s.bg = bg; s.fg = text; s.padding = {16, 16, 16, 16}; s.gap = 12; s.row = false;
        s.min_w = 0; s.min_h = 0;
    } else if (tag == "row") {
        s.row = true; s.gap = 12;
    } else if (tag == "col") {
        s.row = false; s.gap = 12; s.flex_grow = 1.0; s.min_w = 0; s.min_h = 0;
    } else if (tag == "panel" || tag == "card") {
        s.row = false; s.gap = 12; s.padding = {16, 16, 16, 16};
        s.bg = surface; s.border_width = 1; s.border_color = border; s.radius = 10;
    } else if (tag == "grid") {
        s.row = false; s.gap = 12; s.grid_cols = node.intAttr("cols", 2);
    } else if (tag == "scroll") {
        s.row = false; s.gap = 12; s.scroll = true; s.flex_grow = 1.0; s.min_h = 0; s.min_w = 0;
    } else if (tag == "spacer") {
        s.flex_grow = 1.0; s.min_w = 8; s.min_h = 8;
    } else if (tag == "divider") {
        s.bg = border; s.height_set = true; s.height = 1; s.min_h = 1;
    } else if (tag == "heading") {
        const int level = std::clamp(node.intAttr("level", 2), 1, 6);
        s.bold = true;
        s.font_size = level == 1 ? 28.0 : level == 2 ? 22.0 : level == 3 ? 18.0 : 16.0;
        s.fg = text;
    } else if (tag == "text" || tag == "label") {
        s.font_size = 14.0;
        s.fg = node.boolAttr("muted", false) ? muted : text;
    } else if (tag == "badge") {
        s.font_size = 12.0; s.padding = {2, 8, 2, 8}; s.bg = surface2; s.fg = muted; s.radius = 999;
    } else if (tag == "button") {
        const std::string kind = node.getAttr("kind", "secondary");
        s.padding = {9, 14, 9, 14}; s.bg = surface2; s.fg = text;
        s.border_width = 1; s.border_color = border; s.radius = 8; s.font_size = 14.0; s.text_align = 1;
        if (kind == "primary") { s.bg = accent; s.fg = accentText; s.detail_fg = accentText; s.border_color = accent; }
        else if (kind == "ghost") { s.bg.clear(); }
        else if (kind == "danger") { s.bg = danger; s.fg = "#ffffff"; s.border_color = danger; }
    } else if (tag == "input" || tag == "select") {
        s.bg = surface; s.fg = text; s.border_width = 1; s.border_color = border; s.radius = 8;
        s.padding = {9, 11, 9, 11}; s.font_size = 14.0;
    } else if (tag == "textarea") {
        s.bg = surface; s.fg = text; s.border_width = 1; s.border_color = border; s.radius = 8;
        s.padding = {9, 11, 9, 11}; s.font_size = 14.0; s.min_h = 92;
    } else if (tag == "checkbox") {
        s.fg = text; s.font_size = 14.0; s.radius = 4;
    } else if (tag == "slider") {
        s.min_h = 24;
    } else if (tag == "progress") {
        s.min_h = 10;
    } else if (tag == "image") {
        s.bg = surface2; s.radius = 8;
    } else if (tag == "webview") {
        s.bg = surface; s.border_width = 1; s.border_color = border; s.radius = 10; s.min_h = 240; s.flex_grow = 1.0;
    } else if (tag == "option") {
        s.font_size = 14.0;
    }
    return s;
}

void computeStyle(Node &node, const Document &doc, bool is_root) {
    node.is_container = isContainerTag(node.tag) || node.tag == "ui";
    node.is_webview = node.tag == "webview";
    if (node.is_container) node.style = defaultStyle(node, doc.vars, is_root);
    else {
        Style base = defaultStyle(node, doc.vars, is_root);
        node.style = base;
    }
    struct Candidate {
        int specificity;
        int order;
        int sequence;
        std::string prop;
        std::string value;
    };
    std::vector<Candidate> candidates;
    int sequence = 0;
    for (const auto &rule : doc.rules) {
        int bestSpec = -1;
        int bestOrder = 0;
        for (const auto &selector : rule.selectors) {
            if (selectorMatches(selector, node, *doc.root)) {
                if (selector.specificity > bestSpec || (selector.specificity == bestSpec && selector.order > bestOrder)) {
                    bestSpec = selector.specificity;
                    bestOrder = selector.order;
                }
            }
        }
        if (bestSpec < 0) continue;
        for (const auto &decl : rule.decls) {
            if (startsWith(decl.prop, "--")) continue;
            candidates.push_back({bestSpec, bestOrder, sequence++, decl.prop, resolveVars(decl.value, doc.vars)});
        }
    }
    std::stable_sort(candidates.begin(), candidates.end(), [](const Candidate &a, const Candidate &b) {
        if (a.specificity != b.specificity) return a.specificity < b.specificity;
        if (a.order != b.order) return a.order < b.order;
        return a.sequence < b.sequence;
    });
    for (const auto &candidate : candidates) applyDeclaration(node.style, candidate.prop, candidate.value);
    if (node.tag == "ui" && node.style.bg.empty()) node.style.bg = defaultStyle(node, doc.vars, true).bg;
    if (node.has_hidden_override) {
        if (node.hidden_override) node.style.hidden = true;
        else node.style.hidden = false;
    }
    for (auto &child : node.children) computeStyle(*child, doc, false);
}

TextMeasure g_measure;
TextLines g_lines;
std::unordered_map<std::string, int> g_measured;

int textWidth(const std::string &text, double fontSize, bool bold) {
    if (text.empty()) return 0;
    if (g_measure) {
        const std::string key = std::to_string(fontSize) + (bold ? "b" : "n") + text;
        auto it = g_measured.find(key);
        if (it != g_measured.end()) return it->second;
        if (g_measured.size() > 4096) g_measured.clear();
        return g_measured[key] = g_measure(text, fontSize, bold);
    }
    int count = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const unsigned char ch = static_cast<unsigned char>(text[i]);
        if ((ch & 0xC0) != 0x80) ++count;
    }
    double width = static_cast<double>(count) * fontSize * (bold ? 0.60 : 0.56);
    return static_cast<int>(std::ceil(width));
}

int detailWidth(const Node &node) {
    const std::string detail = node.getAttr("detail");
    return detail.empty() ? 0 : kDetailGap + textWidth(detail, node.style.font_size, false);
}

int lineHeight(const Style &style) {
    return std::max(12, static_cast<int>(std::lround(style.font_size * 1.35)));
}

int wrappedLines(const std::string &text, int maxWidth, double fontSize, bool bold) {
    if (text.empty()) return 1;
    if (maxWidth <= 0) return 1;
    if (g_lines) return std::max(1, g_lines(text, maxWidth, fontSize, bold));
    int lines = 0;
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        std::string paragraph = text.substr(start, end - start);
        if (paragraph.empty()) {
            ++lines;
        } else {
            std::string line;
            int paragraphLines = 1;
            for (const auto &word : splitWhitespace(paragraph)) {
                const std::string joined = line.empty() ? word : line + " " + word;
                if (!line.empty() && textWidth(joined, fontSize, bold) > maxWidth) {
                    ++paragraphLines;
                    line = word;
                } else {
                    line = joined;
                }
                // Unbreakable words (paths, URLs) wrap by character in the native labels.
                while (textWidth(line, fontSize, bold) > maxWidth) {
                    std::size_t fit = 1;
                    while (fit < line.size() && textWidth(line.substr(0, fit + 1), fontSize, bold) <= maxWidth) ++fit;
                    while (fit < line.size() && (static_cast<unsigned char>(line[fit]) & 0xC0) == 0x80) ++fit;
                    line.erase(0, fit);
                    ++paragraphLines;
                }
            }
            lines += paragraphLines;
        }
        if (end == text.size()) break;
        start = end + 1;
    }
    return std::max(1, lines);
}

int borderFor(const Style &style) { return std::max(0, style.border_width); }
int padH(const Style &style) { return style.padding.l + style.padding.r; }
int padV(const Style &style) { return style.padding.t + style.padding.b; }
int marginH(const Style &style) { return style.margin.l + style.margin.r; }
int marginV(const Style &style) { return style.margin.t + style.margin.b; }

int clampWidth(const Style &style, int width) {
    width = std::max(0, width);
    if (style.min_w > 0) width = std::max(width, style.min_w);
    if (style.max_w >= 0) width = std::min(width, style.max_w);
    return width;
}

int clampHeight(const Style &style, int height) {
    height = std::max(0, height);
    if (style.min_h > 0) height = std::max(height, style.min_h);
    if (style.max_h >= 0) height = std::min(height, style.max_h);
    return height;
}

int measureWidth(const Node &node);
int measureHeight(const Node &node, int outerWidth);

int naturalLeafWidth(const Node &node) {
    const std::string &tag = node.tag;
    if (isTextTag(tag)) {
        if (node.text.empty()) return padH(node.style) + borderFor(node.style) * 2;
        return textWidth(node.text, node.style.font_size, node.style.bold) + padH(node.style) + borderFor(node.style) * 2;
    }
    if (tag == "button") {
        int width = textWidth(node.text, node.style.font_size, node.style.bold) + padH(node.style) + borderFor(node.style) * 2 + 4 + detailWidth(node);
        return std::max(72, width);
    }
    if (tag == "input" || tag == "select") return 180 + borderFor(node.style) * 2;
    if (tag == "textarea") return 240 + borderFor(node.style) * 2;
    if (tag == "checkbox") return kCheckSize + kCheckGap + padH(node.style) + borderFor(node.style) * 2 + detailWidth(node) +
        std::max(node.intAttr("label-width", 0), textWidth(node.text, node.style.font_size, node.style.bold));
    if (tag == "slider" || tag == "progress") return 180;
    if (tag == "image") return 160;
    if (tag == "webview") return 320;
    if (tag == "divider" || tag == "spacer") return 0;
    return 0;
}

int leafHeight(const Node &node, int outerWidth) {
    const std::string &tag = node.tag;
    if (isTextTag(tag)) {
        int contentWidth = std::max(1, outerWidth - padH(node.style) - borderFor(node.style) * 2);
        int lines = wrappedLines(node.text, contentWidth, node.style.font_size, node.style.bold);
        return lines * lineHeight(node.style) + padV(node.style) + borderFor(node.style) * 2;
    }
    if (tag == "button") {
        int lines = wrappedLines(node.text, std::max(1, outerWidth - padH(node.style) - borderFor(node.style) * 2),
                                 node.style.font_size, node.style.bold);
        return lines * lineHeight(node.style) + padV(node.style) + borderFor(node.style) * 2;
    }
    if (tag == "input" || tag == "select") return 38;
    if (tag == "textarea") {
        int rows = std::clamp(node.intAttr("rows", 4), 1, 100);
        return std::max(92, rows * lineHeight(node.style) + padV(node.style) + borderFor(node.style) * 2);
    }
    if (tag == "checkbox") return lineHeight(node.style) + 6;
    if (tag == "slider") return 24;
    if (tag == "progress") return 10;
    if (tag == "image") return 120;
    if (tag == "webview") return std::max(240, node.style.min_h);
    if (tag == "divider") return 1;
    if (tag == "spacer") return 8;
    return lineHeight(node.style);
}

// Flex main-axis sizes for the visible children of a row, shared by measuring and layout.
std::vector<int> rowWidths(const std::vector<const Node *> &visible, int gap, int contentW) {
    std::vector<int> widths(visible.size(), 0);
    int totalMargins = 0;
    int totalGap = static_cast<int>(visible.empty() ? 0 : (visible.size() - 1) * static_cast<std::size_t>(gap));
    double growSum = 0.0;
    double shrinkSum = 0.0;
    for (std::size_t i = 0; i < visible.size(); ++i) {
        const Node &child = *visible[i];
        int base = child.style.width_set ? child.style.width :
                   (child.style.has_basis ? child.style.basis : measureWidth(child));
        widths[i] = clampWidth(child.style, base);
        totalMargins += marginH(child.style);
        growSum += child.style.flex_grow;
        shrinkSum += child.style.flex_shrink;
    }
    int available = contentW - totalGap - totalMargins;
    int used = 0;
    for (int w : widths) used += w;
    if (available > used && growSum > 0.0) {
        const int extra = available - used;
        int distributed = 0;
        for (std::size_t i = 0; i < visible.size(); ++i) {
            if (visible[i]->style.flex_grow <= 0.0) continue;
            int share = static_cast<int>(std::lround(extra * visible[i]->style.flex_grow / growSum));
            widths[i] = clampWidth(visible[i]->style, widths[i] + share);
            distributed += share;
        }
        if (distributed != extra) {
            for (std::size_t i = visible.size(); i-- > 0;) {
                if (visible[i]->style.flex_grow > 0.0) {
                    widths[i] = clampWidth(visible[i]->style, widths[i] + extra - distributed);
                    break;
                }
            }
        }
    } else if (available < used && shrinkSum > 0.0) {
        int remaining = used - available;
        for (int pass = 0; pass < static_cast<int>(visible.size()) + 1 && remaining > 0; ++pass) {
            double active = 0.0;
            for (std::size_t i = 0; i < visible.size(); ++i) {
                if (visible[i]->style.flex_shrink > 0.0 && widths[i] > visible[i]->style.min_w)
                    active += visible[i]->style.flex_shrink;
            }
            if (active <= 0.0) break;
            bool progressed = false;
            for (std::size_t i = 0; i < visible.size() && remaining > 0; ++i) {
                const Style &cs = visible[i]->style;
                if (cs.flex_shrink <= 0.0) continue;
                int reducible = std::max(0, widths[i] - cs.min_w);
                if (reducible <= 0) continue;
                int share = static_cast<int>(std::lround(remaining * cs.flex_shrink / active));
                if (share <= 0) share = 1;
                share = std::min({share, reducible, remaining});
                widths[i] -= share;
                remaining -= share;
                progressed = true;
            }
            if (!progressed) break;
        }
    }
    return widths;
}

int measureWidth(const Node &node) {
    if (node.style.hidden) return 0;
    if (node.style.width_set) return clampWidth(node.style, node.style.width);
    int width = 0;
    if (!node.is_container || node.tag == "ui") {
        width = naturalLeafWidth(node);
    } else if (node.style.row) {
        int sum = node.style.padding.l + node.style.padding.r + borderFor(node.style) * 2;
        int counted = 0;
        for (std::size_t i = 0; i < node.children.size(); ++i) {
            const Node &child = *node.children[i];
            if (child.style.hidden) continue;
            if (counted++) sum += node.style.gap;
            sum += measureWidth(child) + marginH(child.style);
        }
        width = sum;
    } else if (node.style.grid_cols > 0) {
        int cols = std::clamp(node.style.grid_cols, 1, 8);
        int maxCell = 0;
        for (const auto &child : node.children) {
            if (child->style.hidden) continue;
            maxCell = std::max(maxCell, measureWidth(*child) + marginH(child->style));
        }
        width = node.style.padding.l + node.style.padding.r + borderFor(node.style) * 2 +
                cols * maxCell + std::max(0, cols - 1) * node.style.gap;
    } else {
        int maxChild = 0;
        for (const auto &child : node.children) {
            if (child->style.hidden) continue;
            maxChild = std::max(maxChild, measureWidth(*child) + marginH(child->style));
        }
        width = node.style.padding.l + node.style.padding.r + borderFor(node.style) * 2 + maxChild;
    }
    return clampWidth(node.style, width);
}

int measureHeight(const Node &node, int outerWidth) {
    if (node.style.hidden) return 0;
    outerWidth = std::max(0, outerWidth);
    if (node.style.height_set) return clampHeight(node.style, node.style.height);
    int height = 0;
    if (!node.is_container || node.tag == "ui") {
        height = leafHeight(node, outerWidth);
    } else {
        const Style &style = node.style;
        const int border = borderFor(style);
        const int innerWidth = std::max(0, outerWidth - style.padding.l - style.padding.r - border * 2);
        if (style.grid_cols > 0) {
            std::vector<const Node *> visible;
            for (const auto &child : node.children)
                if (!child->style.hidden) visible.push_back(child.get());
            const int cols = std::clamp(style.grid_cols, 1, 8);
            const int gap = style.gap;
            const int cellWidth = cols > 0 ? std::max(0, (innerWidth - gap * (cols - 1)) / cols) : innerWidth;
            for (std::size_t start = 0; start < visible.size(); start += static_cast<std::size_t>(cols)) {
                int rowHeight = 0;
                for (std::size_t c = 0; c < static_cast<std::size_t>(cols) && start + c < visible.size(); ++c) {
                    const Node &child = *visible[start + c];
                    int childWidth = child.style.width_set ? clampWidth(child.style, child.style.width) :
                                     std::max(0, cellWidth - marginH(child.style));
                    int childH = child.style.height_set ? child.style.height :
                                 measureHeight(child, childWidth);
                    rowHeight = std::max(rowHeight, childH + marginV(child.style));
                }
                height += rowHeight;
                if (start + static_cast<std::size_t>(cols) < visible.size()) height += gap;
            }
        } else if (style.row) {
            std::vector<const Node *> visible;
            for (const auto &child : node.children)
                if (!child->style.hidden) visible.push_back(child.get());
            const int gap = style.gap;
            const std::vector<int> widths = rowWidths(visible, gap, innerWidth);
            int maxHeight = 0;
            for (std::size_t i = 0; i < visible.size(); ++i) {
                const Node &child = *visible[i];
                int childH = child.style.height_set ? clampHeight(child.style, child.style.height) :
                             measureHeight(child, widths[i]);
                maxHeight = std::max(maxHeight, childH + marginV(child.style));
            }
            height = maxHeight;
        } else {
            int totalMargins = 0;
            int totalGap = 0;
            int count = 0;
            for (const auto &child : node.children) {
                if (child->style.hidden) continue;
                const Style &cs = child->style;
                int childWidth = cs.width_set ? cs.width : std::max(0, innerWidth - marginH(cs));
                childWidth = clampWidth(cs, childWidth);
                int childH = cs.height_set ? clampHeight(cs, cs.height) :
                             (cs.has_basis && cs.flex_grow <= 0.0 ? cs.basis : measureHeight(*child, childWidth));
                height += childH;
                totalMargins += marginV(cs);
                ++count;
            }
            if (count > 1) totalGap = (count - 1) * style.gap;
            height += totalMargins + totalGap;
        }
        height += padV(style) + border * 2;
    }
    return clampHeight(node.style, height);
}

void layoutNode(Node &node, int x, int y, int width, int height, const Node &root);

void layoutContainer(Node &node, const Style &style, int contentX, int contentY, int contentW, int contentH) {
    std::vector<Node *> visible;
    for (auto &child : node.children)
        if (!child->style.hidden) visible.push_back(child.get());
    int maxBottom = contentY;
    if (visible.empty()) {
        node.scroll_height = contentH + padV(style) + borderFor(style) * 2;
        return;
    }
    if (style.grid_cols > 0) {
        const int cols = std::clamp(style.grid_cols, 1, 8);
        const int gap = style.gap;
        const int cellWidth = std::max(0, (contentW - gap * (cols - 1)) / cols);
        std::size_t index = 0;
        int rowY = contentY;
        while (index < visible.size()) {
            std::size_t rowEnd = std::min(visible.size(), index + static_cast<std::size_t>(cols));
            int rowHeight = 0;
            for (std::size_t i = index; i < rowEnd; ++i) {
                Node &child = *visible[i];
                int cw = child.style.width_set ? clampWidth(child.style, child.style.width) :
                         std::max(0, cellWidth - marginH(child.style));
                int ch = child.style.height_set ? clampHeight(child.style, child.style.height) : measureHeight(child, cw);
                rowHeight = std::max(rowHeight, ch + marginV(child.style));
            }
            for (std::size_t i = index; i < rowEnd; ++i) {
                Node &child = *visible[i];
                const std::size_t col = i - index;
                int cw = child.style.width_set ? clampWidth(child.style, child.style.width) :
                         std::max(0, cellWidth - marginH(child.style));
                int ch = child.style.height_set ? clampHeight(child.style, child.style.height) : measureHeight(child, cw);
                int cx = contentX + static_cast<int>(col) * (cellWidth + gap) + child.style.margin.l;
                int cy = rowY + child.style.margin.t;
                layoutNode(child, cx, cy, cw, ch, node);
                maxBottom = std::max(maxBottom, cy + ch + child.style.margin.b);
            }
            rowY += rowHeight + gap;
            index = rowEnd;
        }
        node.scroll_height = std::max(contentH, maxBottom - contentY) + padV(style) + borderFor(style) * 2;
        return;
    }
    const int gap = style.gap;
    if (style.row) {
        const std::vector<int> widths = rowWidths({visible.begin(), visible.end()}, gap, contentW);
        int cursor = contentX;
        for (std::size_t i = 0; i < visible.size(); ++i) {
            Node &child = *visible[i];
            const Style &cs = child.style;
            int childX = cursor + cs.margin.l;
            int childW = widths[i];
            int childH = 0;
            if (cs.height_set) childH = clampHeight(cs, cs.height);
            else if (!cs.stretch) childH = measureHeight(child, childW);
            else childH = std::max(0, contentH - cs.margin.t - cs.margin.b);
            if (childH == 0 && !cs.height_set && cs.stretch)
                childH = measureHeight(child, childW);
            int childY = contentY + cs.margin.t;
            if (cs.align_center) childY = contentY + (contentH - childH) / 2;
            layoutNode(child, childX, childY, childW, childH, node);
            maxBottom = std::max(maxBottom, childY + childH + cs.margin.b);
            cursor = childX + childW + cs.margin.r + gap;
        }
    } else {
        std::vector<int> heights(visible.size(), 0);
        int totalMargins = 0;
        int totalGap = static_cast<int>((visible.size() - 1) * static_cast<std::size_t>(gap));
        double growSum = 0.0;
        double shrinkSum = 0.0;
        for (std::size_t i = 0; i < visible.size(); ++i) {
            Node &child = *visible[i];
            const Style &cs = child.style;
            int childW = cs.width_set ? cs.width : std::max(0, contentW - marginH(cs));
            if (!cs.width_set && !cs.stretch) childW = std::min(childW, measureWidth(child));
            childW = clampWidth(cs, childW);
            int base = cs.height_set ? cs.height :
                       (cs.has_basis ? cs.basis : measureHeight(child, childW));
            heights[i] = clampHeight(cs, base);
            totalMargins += marginV(cs);
            growSum += cs.flex_grow;
            shrinkSum += cs.flex_shrink;
        }
        int available = contentH - totalGap - totalMargins;
        int used = 0;
        for (int h : heights) used += h;
        if (available > used && growSum > 0.0) {
            const int extra = available - used;
            int distributed = 0;
            for (std::size_t i = 0; i < visible.size(); ++i) {
                if (visible[i]->style.flex_grow <= 0.0) continue;
                int share = static_cast<int>(std::lround(extra * visible[i]->style.flex_grow / growSum));
                heights[i] = clampHeight(visible[i]->style, heights[i] + share);
                distributed += share;
            }
            if (distributed != extra) {
                for (std::size_t i = visible.size(); i-- > 0;) {
                    if (visible[i]->style.flex_grow > 0.0) {
                        heights[i] = clampHeight(visible[i]->style, heights[i] + extra - distributed);
                        break;
                    }
                }
            }
        } else if (available < used && shrinkSum > 0.0) {
            int remaining = used - available;
            for (int pass = 0; pass < static_cast<int>(visible.size()) + 1 && remaining > 0; ++pass) {
                double active = 0.0;
                for (std::size_t i = 0; i < visible.size(); ++i) {
                    if (visible[i]->style.flex_shrink > 0.0 && heights[i] > visible[i]->style.min_h)
                        active += visible[i]->style.flex_shrink;
                }
                if (active <= 0.0) break;
                bool progressed = false;
                for (std::size_t i = 0; i < visible.size() && remaining > 0; ++i) {
                    const Style &cs = visible[i]->style;
                    if (cs.flex_shrink <= 0.0) continue;
                    int reducible = std::max(0, heights[i] - cs.min_h);
                    if (reducible <= 0) continue;
                    int share = static_cast<int>(std::lround(remaining * cs.flex_shrink / active));
                    if (share <= 0) share = 1;
                    share = std::min({share, reducible, remaining});
                    heights[i] -= share;
                    remaining -= share;
                    progressed = true;
                }
                if (!progressed) break;
            }
        }
        int cursor = contentY;
        for (std::size_t i = 0; i < visible.size(); ++i) {
            Node &child = *visible[i];
            const Style &cs = child.style;
            int childX = contentX + cs.margin.l;
            int childW = cs.width_set ? cs.width : std::max(0, contentW - marginH(cs));
            if (!cs.width_set && !cs.stretch) childW = std::min(childW, measureWidth(child));
            childW = clampWidth(cs, childW);
            if (cs.width_set && cs.align_center) childX = contentX + (contentW - childW) / 2;
            int childY = cursor + cs.margin.t;
            int childH = heights[i];
            layoutNode(child, childX, childY, childW, childH, node);
            maxBottom = std::max(maxBottom, childY + childH + cs.margin.b);
            cursor = childY + childH + cs.margin.b + gap;
        }
    }
    node.scroll_height = std::max(contentH, maxBottom - contentY) + padV(style) + borderFor(style) * 2;
}

void layoutNode(Node &node, int x, int y, int width, int height, const Node &root) {
    if (node.style.hidden) {
        node.rect = {x, y, 0, 0};
        node.content_x = x;
        node.content_y = y;
        return;
    }
    (void)root;
    node.rect = {x, y, std::max(0, width), std::max(0, height)};
    const Style &style = node.style;
    const int border = borderFor(style);
    node.content_x = x + border + style.padding.l;
    node.content_y = y + border + style.padding.t;
    const int contentW = std::max(0, width - style.padding.l - style.padding.r - border * 2);
    const int contentH = std::max(0, height - style.padding.t - style.padding.b - border * 2);
    node.scroll_height = height;
    if (!node.is_container) return;
    layoutContainer(node, style, node.content_x, node.content_y, contentW, contentH);
}

} // namespace

// ---- Node helpers ----

std::string Node::getAttr(std::string_view name, std::string fallback) const {
    for (const auto &[key, value] : attrs)
        if (key == name) return value;
    return fallback;
}

bool Node::hasAttr(std::string_view name) const {
    for (const auto &[key, unused] : attrs) {
        (void)unused;
        if (key == name) return true;
    }
    return false;
}

bool Node::boolAttr(std::string_view name, bool fallback) const {
    if (!hasAttr(name)) return fallback;
    const std::string value = toLower(trim(getAttr(name)));
    if (value.empty() || value == "true" || value == "1" || value == "yes" || value == "on") return true;
    if (value == "false" || value == "0" || value == "no" || value == "off") return false;
    return fallback;
}

int Node::intAttr(std::string_view name, int fallback) const {
    if (!hasAttr(name)) return fallback;
    double value = 0.0;
    return parseNumber(getAttr(name), value) ? static_cast<int>(std::lround(value)) : fallback;
}

void Node::setAttr(std::string_view name, std::string value) {
    for (auto &[key, existing] : attrs) {
        if (key == name) { existing = std::move(value); syncDerived(*this); return; }
    }
    attrs.emplace_back(std::string(name), std::move(value));
    syncDerived(*this);
}

void Node::removeAttr(std::string_view name) {
    attrs.erase(std::remove_if(attrs.begin(), attrs.end(), [&](const auto &entry) { return entry.first == name; }), attrs.end());
    syncDerived(*this);
}

Node *Node::findById(std::string_view value) {
    if (!value.empty() && id == value) return this;
    for (auto &child : children)
        if (auto *found = child->findById(value)) return found;
    return nullptr;
}

// ---- Public helpers ----

std::string trim(std::string_view text) {
    std::size_t start = 0;
    while (start < text.size() && std::isspace(static_cast<unsigned char>(text[start]))) ++start;
    std::size_t end = text.size();
    while (end > start && std::isspace(static_cast<unsigned char>(text[end - 1]))) --end;
    return std::string(text.substr(start, end - start));
}

std::string toLower(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (char ch : text) out += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return out;
}

std::vector<std::string> splitClasses(std::string_view text) {
    std::vector<std::string> out;
    for (const auto &token : splitWhitespace(text)) {
        bool valid = !token.empty() && (std::isalpha(static_cast<unsigned char>(token[0])) || token[0] == '_');
        for (char ch : token) {
            if (!(std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == '-')) valid = false;
        }
        if (valid) out.push_back(token);
    }
    return out;
}

std::string jsonEscape(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (unsigned char ch : text) {
        switch (ch) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (ch < 0x20) {
                static const char *hex = "0123456789abcdef";
                out += "\\u00";
                out += hex[(ch >> 4) & 0xF];
                out += hex[ch & 0xF];
            } else {
                out += static_cast<char>(ch);
            }
        }
    }
    return out;
}

void setTextMeasure(TextMeasure measure, TextLines lines) {
    g_measure = std::move(measure);
    g_lines = std::move(lines);
    g_measured.clear();
}

std::unique_ptr<Document> loadDocument(const std::string &markup_path,
                                       const std::string &css_path,
                                       std::string &error) {
    bool ok = false;
    const std::string xml = readFile(markup_path, ok);
    if (!ok) {
        error = "cannot read markup file: " + markup_path;
        return nullptr;
    }
    std::string css;
    if (!css_path.empty()) {
        css = readFile(css_path, ok);
        if (!ok) {
            error = "cannot read stylesheet: " + css_path;
            return nullptr;
        }
    }
    auto doc = std::make_unique<Document>();
    doc->markup_path = markup_path;
    doc->css_path = css_path;
    doc->base_dir = directoryOf(markup_path);
    XmlParser xml_parser(xml, error);
    doc->root = xml_parser.parse();
    if (!doc->root) {
        if (error.empty()) error = "XML parse error";
        return nullptr;
    }
    if (doc->root->tag != "ui") {
        error = "root element must be <ui>";
        return nullptr;
    }
    std::string theme = toLower(trim(doc->root->getAttr("theme", "auto")));
    doc->theme = theme == "light" ? "light" : "dark";
    doc->rules = parseCss(css);
    buildClasses(*doc->root, true, doc->theme);
    std::map<std::string, std::string> vars;
    if (doc->theme == "light") {
        vars = {{"--neat-bg", "#f5f6f8"}, {"--neat-surface", "#ffffff"}, {"--neat-surface-2", "#eef1f5"},
                {"--neat-text", "#17202b"}, {"--neat-muted", "#5c6b7a"}, {"--neat-border", "#d5dbe3"},
                {"--neat-accent", "#2f6feb"}, {"--neat-accent-text", "#ffffff"}, {"--neat-danger", "#c93a3a"}};
    } else {
        vars = {{"--neat-bg", "#151920"}, {"--neat-surface", "#1e242e"}, {"--neat-surface-2", "#27303c"},
                {"--neat-text", "#eef2f7"}, {"--neat-muted", "#a5b2c2"}, {"--neat-border", "#354151"},
                {"--neat-accent", "#6b9bff"}, {"--neat-accent-text", "#ffffff"}, {"--neat-danger", "#c93a3a"}};
    }
    doc->vars = vars;
    collectVars(*doc, doc->vars);
    applyStyles(*doc);
    return doc;
}

void applyStyles(Document &doc) {
    if (!doc.root) return;
    buildClasses(*doc.root, true, doc.theme);
    doc.vars.clear();
    if (doc.theme == "light") {
        doc.vars = {{"--neat-bg", "#f5f6f8"}, {"--neat-surface", "#ffffff"}, {"--neat-surface-2", "#eef1f5"},
                    {"--neat-text", "#17202b"}, {"--neat-muted", "#5c6b7a"}, {"--neat-border", "#d5dbe3"},
                    {"--neat-accent", "#2f6feb"}, {"--neat-accent-text", "#ffffff"}, {"--neat-danger", "#c93a3a"}};
    } else {
        doc.vars = {{"--neat-bg", "#151920"}, {"--neat-surface", "#1e242e"}, {"--neat-surface-2", "#27303c"},
                    {"--neat-text", "#eef2f7"}, {"--neat-muted", "#a5b2c2"}, {"--neat-border", "#354151"},
                    {"--neat-accent", "#6b9bff"}, {"--neat-accent-text", "#ffffff"}, {"--neat-danger", "#c93a3a"}};
    }
    std::map<std::string, std::string> defaults = doc.vars;
    collectVars(doc, doc.vars);
    for (const auto &[key, value] : defaults) {
        if (!doc.vars.count(key)) doc.vars[key] = value;
    }
    doc.root->parent = nullptr;
    computeStyle(*doc.root, doc, true);
}

void layoutDocument(Document &doc, int width, int height) {
    if (!doc.root) return;
    layoutNode(*doc.root, 0, 0, width, height, *doc.root);
}

Node *findById(Document &doc, std::string_view id) {
    return doc.root ? doc.root->findById(id) : nullptr;
}

bool parseHostCommand(std::string_view json, HostCommand &out) {
    Json root;
    JsonParser parser(json);
    if (!parser.parse(root) || root.kind != Json::Kind::Object) return false;
    out = HostCommand{};
    auto kind = root.object.find("neat");
    if (kind == root.object.end() || kind->second.kind != Json::Kind::String) return false;
    out.kind = kind->second.string;
    auto id = root.object.find("id");
    if (id != root.object.end() && id->second.kind == Json::Kind::String) out.id = id->second.string;
    auto text = root.object.find("text");
    if (text != root.object.end()) {
        if (text->second.kind == Json::Kind::String) { out.text = text->second.string; out.has_text = true; }
        else if (text->second.kind == Json::Kind::Number) { out.text = std::to_string(static_cast<long long>(text->second.number)); out.has_text = true; }
        else if (text->second.kind == Json::Kind::Null) { out.text.clear(); out.has_text = true; }
    }
    auto detail = root.object.find("detail");
    if (detail != root.object.end() && detail->second.kind == Json::Kind::String) {
        out.detail = detail->second.string; out.has_detail = true;
    }
    auto value = root.object.find("value");
    if (value != root.object.end()) {
        if (value->second.kind == Json::Kind::String) out.value = value->second.string;
        else if (value->second.kind == Json::Kind::Number) out.value = std::to_string(static_cast<long long>(value->second.number));
        else if (value->second.kind == Json::Kind::Bool) out.value = value->second.boolean ? "true" : "false";
        out.has_value = true;
    }
    auto checked = root.object.find("checked");
    if (checked != root.object.end() && checked->second.kind == Json::Kind::Bool) {
        out.has_checked = true; out.checked = checked->second.boolean;
    }
    auto disabled = root.object.find("disabled");
    if (disabled != root.object.end() && disabled->second.kind == Json::Kind::Bool) {
        out.has_disabled = true; out.disabled = disabled->second.boolean;
    }
    auto visible = root.object.find("visible");
    if (visible != root.object.end() && visible->second.kind == Json::Kind::Bool) {
        out.has_visible = true; out.visible = visible->second.boolean;
    }
    auto src = root.object.find("src");
    if (src != root.object.end() && src->second.kind == Json::Kind::String) out.src = src->second.string;
    auto readList = [&](const char *key, std::vector<std::string> &target) {
        auto it = root.object.find(key);
        if (it == root.object.end() || it->second.kind != Json::Kind::Array) return;
        for (const auto &item : it->second.array) {
            if (item.kind != Json::Kind::String) continue;
            const bool valid = !item.string.empty() &&
                (std::isalpha(static_cast<unsigned char>(item.string[0])) || item.string[0] == '_') &&
                std::all_of(item.string.begin(), item.string.end(), [](char ch) {
                    return std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == '-';
                });
            if (valid) target.push_back(item.string);
        }
    };
    readList("ids", out.ids);
    readList("add", out.add_classes);
    readList("remove", out.remove_classes);
    return true;
}

} // namespace neatu
