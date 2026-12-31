#include "frontend/lexer.h"

#include <cctype>
#include <limits>
#include <unordered_map>

namespace nife {

Lexer::Lexer(std::string_view source, Diagnostics& diagnostics)
    : source_(source), diags_(diagnostics) {}

bool Lexer::atEnd() const { return pos_ >= source_.size(); }

char Lexer::peek(std::size_t ahead) const {
    const std::size_t i = pos_ + ahead;
    return i < source_.size() ? source_[i] : '\0';
}

char Lexer::advance() {
    const char c = source_[pos_++];
    if (c == '\n') {
        ++line_;
        col_ = 1;
    } else {
        ++col_;
    }
    return c;
}

void Lexer::skipSpaceAndComments() {
    for (;;) {
        while (!atEnd() && std::isspace(static_cast<unsigned char>(peek()))) advance();
        if (peek() == '/' && peek(1) == '/') {
            while (!atEnd() && peek() != '\n') advance();
            continue;
        }
        if (peek() == '/' && peek(1) == '*') {
            const SourceLoc start = {line_, col_, pos_};
            advance();
            advance();
            bool closed = false;
            while (!atEnd()) {
                if (peek() == '*' && peek(1) == '/') {
                    advance();
                    advance();
                    closed = true;
                    break;
                }
                advance();
            }
            if (!closed) diags_.error(start, "E0101", "unterminated block comment");
            continue;
        }
        break;
    }
}

Token Lexer::lexIdentifierOrKeyword() {
    Token t;
    t.loc = {line_, col_, pos_};
    const std::size_t start = pos_;
    while (!atEnd()) {
        const unsigned char c = static_cast<unsigned char>(peek());
        if (!std::isalnum(c) && c != '_') break;
        advance();
    }
    t.text = std::string(source_.substr(start, pos_ - start));
    static const std::unordered_map<std::string_view, TokenKind> keywords = {
        {"namespace", TokenKind::Namespace}, {"using", TokenKind::Using},
        {"public", TokenKind::Public}, {"private", TokenKind::Private},
        {"export", TokenKind::Export},
        {"static", TokenKind::Static}, {"struct", TokenKind::Struct},
        {"extern", TokenKind::Extern}, {"unsafe", TokenKind::Unsafe},
        {"enum", TokenKind::Enum}, {"interface", TokenKind::Interface},
        {"impl", TokenKind::Impl}, {"in", TokenKind::In},
        {"ref", TokenKind::Ref}, {"mut", TokenKind::Mut},
        {"this", TokenKind::This}, {"as", TokenKind::As},
        {"match", TokenKind::Match}, {"if", TokenKind::If},
        {"else", TokenKind::Else}, {"while", TokenKind::While},
        {"break", TokenKind::Break}, {"continue", TokenKind::Continue},
        {"return", TokenKind::Return}, {"true", TokenKind::True},
        {"false", TokenKind::False},
    };
    const auto it = keywords.find(t.text);
    t.kind = it == keywords.end() ? TokenKind::Identifier : it->second;
    return t;
}

Token Lexer::lexNumber() {
    Token t;
    t.loc = {line_, col_, pos_};
    const std::size_t start = pos_;
    int base = 10;
    if (peek() == '0' && (peek(1) == 'x' || peek(1) == 'X')) {
        base = 16;
        advance();
        advance();
    } else if (peek() == '0' && (peek(1) == 'b' || peek(1) == 'B')) {
        base = 2;
        advance();
        advance();
    }

    std::uint64_t value = 0;
    const std::uint64_t baseValue = static_cast<std::uint64_t>(base);
    bool anyDigit = false;
    bool overflow = false;
    while (!atEnd()) {
        const char c = peek();
        if (c == '_') {
            advance();
            continue;
        }
        int digit = -1;
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (base == 16 && c >= 'a' && c <= 'f') digit = 10 + (c - 'a');
        else if (base == 16 && c >= 'A' && c <= 'F') digit = 10 + (c - 'A');
        if (digit < 0 || digit >= base) break;
        anyDigit = true;
        advance();
        const std::uint64_t v = static_cast<std::uint64_t>(digit);
        if (value > (std::numeric_limits<std::uint64_t>::max() - v) / baseValue) {
            overflow = true;
        } else {
            value = value * baseValue + v;
        }
    }
    if (!anyDigit) {
        diags_.error(t.loc, "E0102", "integer literal has no digits");
    }
    const bool floating =
        base == 10 && ((peek() == '.' && peek(1) != '.') || peek() == 'e' || peek() == 'E');
    if (floating) {
        auto digit = [](char c) { return c >= '0' && c <= '9'; };
        auto digits = [&] {
            if (!digit(peek()) && peek() != '_') diags_.error(t.loc, "E0107", "expected digits in floating-point literal");
            while (digit(peek()) || peek() == '_') advance();
        };
        if (peek() == '.') {
            advance();
            digits();
        }
        if (peek() == 'e' || peek() == 'E') {
            advance();
            if (peek() == '+' || peek() == '-') advance();
            digits();
        }
        t.kind = TokenKind::FloatLiteral;
        for (std::size_t i = start; i < pos_; ++i) {
            if (source_[i] != '_') {
                t.text.push_back(source_[i]);
            } else if (!digit(source_[i - 1]) || i + 1 == pos_ || !digit(source_[i + 1])) {
                diags_.error(t.loc, "E0107", "'_' must separate digits in floating-point literals");
                break;
            }
        }
    } else {
        if (anyDigit) {
            auto validDigit = [base](char c) {
                if (c >= '0' && c <= '9') return c - '0' < base;
                if (base == 16 && c >= 'a' && c <= 'f') return true;
                if (base == 16 && c >= 'A' && c <= 'F') return true;
                return false;
            };
            for (std::size_t i = start; i < pos_; ++i) {
                if (source_[i] != '_') continue;
                if (i == start || i + 1 == pos_ || !validDigit(source_[i - 1]) ||
                    !validDigit(source_[i + 1])) {
                    diags_.error(t.loc, "E0107", "'_' must separate digits in integer literals");
                    break;
                }
            }
        }
        t.kind = TokenKind::Integer;
        t.text = std::string(source_.substr(start, pos_ - start));
        t.intValue = value;
        t.intOverflow = overflow;
    }
    if (!atEnd()) {
        const unsigned char c = static_cast<unsigned char>(peek());
        if (std::isalpha(c) || c == '_') {
            const SourceLoc bad = {line_, col_, pos_};
            while (!atEnd()) {
                const unsigned char d = static_cast<unsigned char>(peek());
                if (!std::isalnum(d) && d != '_') break;
                advance();
            }
            diags_.error(bad, "E0103", floating ? "floating-point literal suffixes are not supported"
                                                : "integer literal suffixes are not supported");
        }
    }
    return t;
}

Token Lexer::lexString() {
    Token t;
    t.loc = {line_, col_, pos_};
    advance();
    std::string value;
    bool closed = false;
    bool reported = false;
    while (!atEnd()) {
        char c = advance();
        if (c == '"') {
            closed = true;
            break;
        }
        if (c == '\n') {
            diags_.error(t.loc, "E0104", "unterminated string literal");
            reported = true;
            break;
        }
        if (c == '\0') {
            diags_.error(t.loc, "E0105", "string literal cannot contain NUL");
        } else if (c == '\\') {
            if (atEnd()) break;
            char e = advance();
            switch (e) {
                case 'n': value.push_back('\n'); break;
                case 'r': value.push_back('\r'); break;
                case 't': value.push_back('\t'); break;
                case '\\': value.push_back('\\'); break;
                case '"': value.push_back('"'); break;
                case '0': diags_.error(t.loc, "E0105", "string literal cannot contain NUL"); break;
                case 'x': {
                    auto hexValue = [](char c) -> int {
                        if (c >= '0' && c <= '9') return c - '0';
                        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
                        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
                        return -1;
                    };
                    if (atEnd()) { diags_.error(t.loc, "E0106", "incomplete hex string escape"); break; }
                    const int hi = hexValue(peek());
                    if (hi < 0) { diags_.error(t.loc, "E0106", "invalid hex string escape"); break; }
                    advance();
                    if (atEnd()) { diags_.error(t.loc, "E0106", "incomplete hex string escape"); break; }
                    const int lo = hexValue(peek());
                    if (lo < 0) { diags_.error(t.loc, "E0106", "invalid hex string escape"); break; }
                    advance();
                    const int byte = (hi << 4) | lo;
                    if (byte == 0) diags_.error(t.loc, "E0105", "string literal cannot contain NUL");
                    else value.push_back(static_cast<char>(byte));
                    break;
                }
                case 'u': {
                    std::uint64_t code = 0;
                    int digits = 0;
                    if (!atEnd() && peek() == '{') {
                        advance();
                        while (!atEnd() && peek() != '}') {
                            const char h = peek();
                            int v = -1;
                            if (h >= '0' && h <= '9') v = h - '0';
                            else if (h >= 'a' && h <= 'f') v = 10 + (h - 'a');
                            else if (h >= 'A' && h <= 'F') v = 10 + (h - 'A');
                            if (v < 0 || ++digits > 6) { diags_.error(t.loc, "E0106", "invalid unicode escape"); break; }
                            code = code * 16 + static_cast<std::uint64_t>(v);
                            advance();
                        }
                        if (atEnd() || peek() != '}' || digits == 0) {
                            diags_.error(t.loc, "E0106", "invalid unicode escape");
                            break;
                        }
                        advance();
                    } else {
                        for (int i = 0; i < 4; ++i) {
                            if (atEnd()) { diags_.error(t.loc, "E0106", "incomplete unicode escape"); break; }
                            const char h = peek();
                            int v = -1;
                            if (h >= '0' && h <= '9') v = h - '0';
                            else if (h >= 'a' && h <= 'f') v = 10 + (h - 'a');
                            else if (h >= 'A' && h <= 'F') v = 10 + (h - 'A');
                            if (v < 0) { diags_.error(t.loc, "E0106", "invalid unicode escape"); break; }
                            code = code * 16 + static_cast<std::uint64_t>(v);
                            advance();
                        }
                    }
                    if (code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF)) {
                        diags_.error(t.loc, "E0106", "invalid unicode scalar value");
                        break;
                    }
                    if (code == 0) {
                        diags_.error(t.loc, "E0105", "string literal cannot contain NUL");
                        break;
                    }
                    if (code < 0x80) value.push_back(static_cast<char>(code));
                    else if (code < 0x800) {
                        value.push_back(static_cast<char>(0xC0 | (code >> 6)));
                        value.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                    } else if (code < 0x10000) {
                        value.push_back(static_cast<char>(0xE0 | (code >> 12)));
                        value.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
                        value.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                    } else {
                        value.push_back(static_cast<char>(0xF0 | (code >> 18)));
                        value.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
                        value.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
                        value.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                    }
                    break;
                }
                default: diags_.error(t.loc, "E0106", "invalid string escape"); break;
            }
        } else {
            value.push_back(c);
        }
    }
    if (!closed && !reported) diags_.error(t.loc, "E0104", "unterminated string literal");
    t.kind = TokenKind::StringLiteral;
    t.text = std::move(value);
    return t;
}

std::vector<Token> Lexer::lex() {
    std::vector<Token> tokens;
    tokens.reserve(source_.size() / 8 + 16);
    for (;;) {
        skipSpaceAndComments();
        if (atEnd()) {
            Token eof;
            eof.kind = TokenKind::End;
            eof.loc = {line_, col_, pos_};
            tokens.push_back(std::move(eof));
            break;
        }
        const char c = peek();
        const unsigned char uc = static_cast<unsigned char>(c);
        if (std::isalpha(uc) || c == '_') {
            tokens.push_back(lexIdentifierOrKeyword());
            continue;
        }
        if (std::isdigit(uc)) {
            tokens.push_back(lexNumber());
            continue;
        }
        if (c == '"') {
            tokens.push_back(lexString());
            continue;
        }

        Token t;
        t.loc = {line_, col_, pos_};
        auto emit = [&](TokenKind kind, std::size_t len) {
            t.kind = kind;
            t.text = std::string(source_.substr(pos_, len));
            for (std::size_t i = 0; i < len; ++i) advance();
            tokens.push_back(std::move(t));
        };

        const char n = peek(1);
        if (c == '&' && n == '&') { emit(TokenKind::AmpAmp, 2); continue; }
        if (c == '|' && n == '|') { emit(TokenKind::PipePipe, 2); continue; }
        if (c == '=' && n == '=') { emit(TokenKind::EqEq, 2); continue; }
        if (c == '!' && n == '=') { emit(TokenKind::BangEq, 2); continue; }
        if (c == '<' && n == '=') { emit(TokenKind::Le, 2); continue; }
        if (c == '>' && n == '=') { emit(TokenKind::Ge, 2); continue; }
        if (c == '<' && n == '<' && peek(2) == '=') { emit(TokenKind::LtLtEq, 3); continue; }
        if (c == '>' && n == '>' && peek(2) == '=') { emit(TokenKind::GtGtEq, 3); continue; }
        if (c == '<' && n == '<') { emit(TokenKind::LtLt, 2); continue; }
        if (c == '>' && n == '>') { emit(TokenKind::GtGt, 2); continue; }
        if (c == '=' && n == '>') { emit(TokenKind::Arrow, 2); continue; }
        if (c == '+' && n == '=') { emit(TokenKind::PlusEq, 2); continue; }
        if (c == '-' && n == '=') { emit(TokenKind::MinusEq, 2); continue; }
        if (c == '*' && n == '=') { emit(TokenKind::StarEq, 2); continue; }
        if (c == '/' && n == '=') { emit(TokenKind::SlashEq, 2); continue; }
        if (c == '%' && n == '=') { emit(TokenKind::PercentEq, 2); continue; }
        if (c == '&' && n == '=') { emit(TokenKind::AmpEq, 2); continue; }
        if (c == '|' && n == '=') { emit(TokenKind::PipeEq, 2); continue; }
        if (c == '^' && n == '=') { emit(TokenKind::CaretEq, 2); continue; }
        if (c == ':' && n == ':') { emit(TokenKind::ColonColon, 2); continue; }
        if (c == '.' && n == '.') {
            if (peek(2) == '=') emit(TokenKind::DotDotEq, 3);
            else emit(TokenKind::DotDot, 2);
            continue;
        }

        switch (c) {
            case '+': emit(TokenKind::Plus, 1); break;
            case '-': emit(TokenKind::Minus, 1); break;
            case '*': emit(TokenKind::Star, 1); break;
            case '/': emit(TokenKind::Slash, 1); break;
            case '%': emit(TokenKind::Percent, 1); break;
            case '&': emit(TokenKind::Amp, 1); break;
            case '|': emit(TokenKind::Pipe, 1); break;
            case '^': emit(TokenKind::Caret, 1); break;
            case '~': emit(TokenKind::Tilde, 1); break;
            case '!': emit(TokenKind::Bang, 1); break;
            case '=': emit(TokenKind::Eq, 1); break;
            case '<': emit(TokenKind::Lt, 1); break;
            case '>': emit(TokenKind::Gt, 1); break;
            case '?': emit(TokenKind::Question, 1); break;
            case ':': emit(TokenKind::Colon, 1); break;
            case '.': emit(TokenKind::Dot, 1); break;
            case ',': emit(TokenKind::Comma, 1); break;
            case ';': emit(TokenKind::Semicolon, 1); break;
            case '(': emit(TokenKind::LParen, 1); break;
            case ')': emit(TokenKind::RParen, 1); break;
            case '{': emit(TokenKind::LBrace, 1); break;
            case '}': emit(TokenKind::RBrace, 1); break;
            case '[': emit(TokenKind::LBracket, 1); break;
            case ']': emit(TokenKind::RBracket, 1); break;
            default:
                diags_.error(t.loc, "E0100", std::string("unexpected character '") + c + "'");
                advance();
                break;
        }
    }
    return tokens;
}

}
