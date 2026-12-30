#include "frontend/parser.h"

#include <limits>
#include <memory>
#include <utility>

namespace nife {

namespace {

std::unique_ptr<Expr> makeExpr(Expr::Kind kind, SourceLoc loc) {
    auto e = std::make_unique<Expr>();
    e->kind = kind;
    e->loc = loc;
    return e;
}

std::unique_ptr<Stmt> makeStmt(Stmt::Kind kind, SourceLoc loc) {
    auto s = std::make_unique<Stmt>();
    s->kind = kind;
    s->loc = loc;
    return s;
}

bool startsTryOperand(const Token& keyword, const Token& next) {
    switch (next.kind) {
        case TokenKind::LParen:
            return next.loc.offset > keyword.loc.offset + keyword.text.size();
        case TokenKind::Identifier:
        case TokenKind::Integer:
        case TokenKind::FloatLiteral:
        case TokenKind::StringLiteral:
        case TokenKind::True:
        case TokenKind::False:
        case TokenKind::This:
        case TokenKind::Match:
        case TokenKind::Bang:
        case TokenKind::Tilde:
            return true;
        default:
            return false;
    }
}

int binaryPrecedence(TokenKind k) {
    switch (k) {
        case TokenKind::PipePipe: return 1;
        case TokenKind::AmpAmp: return 2;
        case TokenKind::Pipe: return 3;
        case TokenKind::Caret: return 4;
        case TokenKind::Amp: return 5;
        case TokenKind::EqEq:
        case TokenKind::BangEq: return 6;
        case TokenKind::Lt:
        case TokenKind::Le:
        case TokenKind::Gt:
        case TokenKind::Ge: return 7;
        case TokenKind::LtLt:
        case TokenKind::GtGt: return 8;
        case TokenKind::Plus:
        case TokenKind::Minus: return 9;
        case TokenKind::Star:
        case TokenKind::Slash:
        case TokenKind::Percent: return 10;
        default: return 0;
    }
}

bool isOperatorSelectorToken(TokenKind k) {
    switch (k) {
        case TokenKind::Plus:
        case TokenKind::Minus:
        case TokenKind::Star:
        case TokenKind::Slash:
        case TokenKind::Percent:
        case TokenKind::EqEq:
        case TokenKind::BangEq:
        case TokenKind::Lt:
        case TokenKind::Le:
        case TokenKind::Gt:
        case TokenKind::Ge:
        case TokenKind::Amp:
        case TokenKind::Pipe:
        case TokenKind::Caret:
        case TokenKind::LtLt:
        case TokenKind::GtGt:
        case TokenKind::Bang:
        case TokenKind::Tilde:
        case TokenKind::As:
            return true;
        default:
            return false;
    }
}

bool isAssignOp(TokenKind k) {
    return k == TokenKind::Eq || k == TokenKind::PlusEq || k == TokenKind::MinusEq ||
           k == TokenKind::StarEq || k == TokenKind::SlashEq || k == TokenKind::PercentEq ||
           k == TokenKind::AmpEq || k == TokenKind::PipeEq || k == TokenKind::CaretEq ||
           k == TokenKind::LtLtEq || k == TokenKind::GtGtEq;
}

struct TypeLookaheadState {
    const std::vector<Token>& tokens;
    std::size_t pos;
    bool pendingGt;

    TokenKind kind() const {
        if (pendingGt) return TokenKind::Gt;
        if (pos >= tokens.size()) return TokenKind::End;
        return tokens[pos].kind;
    }

    bool at(TokenKind expected) const { return kind() == expected; }

    void advance() {
        if (pendingGt) {
            pendingGt = false;
            ++pos;
            return;
        }
        if (pos < tokens.size()) ++pos;
    }

    bool atClosingGt() const {
        return at(TokenKind::Gt) || at(TokenKind::GtGt);
    }

    bool consumeClosingGt() {
        if (pendingGt) {
            pendingGt = false;
            ++pos;
            return true;
        }
        if (at(TokenKind::Gt)) {
            ++pos;
            return true;
        }
        if (at(TokenKind::GtGt)) {
            pendingGt = true;
            return true;
        }
        return false;
    }
};

bool scanTypeLookahead(TypeLookaheadState& scan);

int constArgPrecedence(TokenKind kind, bool extended) {
    switch (kind) {
        case TokenKind::PipePipe: return extended ? 1 : 0;
        case TokenKind::AmpAmp: return extended ? 2 : 0;
        case TokenKind::Pipe: return 3;
        case TokenKind::Caret: return 4;
        case TokenKind::Amp: return 5;
        case TokenKind::EqEq:
        case TokenKind::BangEq: return extended ? 6 : 0;
        case TokenKind::Lt:
        case TokenKind::Le:
        case TokenKind::Gt:
        case TokenKind::Ge: return extended ? 7 : 0;
        case TokenKind::LtLt: return 8;
        case TokenKind::GtGt: return extended ? 8 : 0;
        case TokenKind::Plus:
        case TokenKind::Minus: return 9;
        case TokenKind::Star:
        case TokenKind::Slash:
        case TokenKind::Percent: return 10;
        default: return 0;
    }
}

bool startsConstArgExpressionToken(TokenKind kind) {
    switch (kind) {
        case TokenKind::Integer:
        case TokenKind::FloatLiteral:
        case TokenKind::Minus:
        case TokenKind::Plus:
        case TokenKind::Tilde:
        case TokenKind::Bang:
        case TokenKind::True:
        case TokenKind::False:
        case TokenKind::LParen:
            return true;
        default:
            return false;
    }
}

bool isDeclarationNameFollower(TokenKind kind) {
    switch (kind) {
        case TokenKind::Eq:
        case TokenKind::Semicolon:
        case TokenKind::Comma:
        case TokenKind::RParen:
        case TokenKind::LParen:
        case TokenKind::LBrace:
        case TokenKind::RBrace:
        case TokenKind::Lt:
            return true;
        default:
            return false;
    }
}

bool isUnparenthesizedConstArgOperator(TokenKind kind) {
    switch (kind) {
        case TokenKind::EqEq:
        case TokenKind::BangEq:
        case TokenKind::Lt:
        case TokenKind::Le:
        case TokenKind::Ge:
        case TokenKind::AmpAmp:
        case TokenKind::PipePipe:
        case TokenKind::As:
        case TokenKind::Question:
        case TokenKind::Colon:
            return true;
        default:
            return false;
    }
}

bool scanConstExpressionLookahead(TypeLookaheadState& scan, int minPrec, bool extended);
bool scanConstExprTailLookahead(TypeLookaheadState& scan, int minPrec, bool extended);

bool scanConstUnaryLookahead(TypeLookaheadState& scan, bool extended) {
    while (scan.at(TokenKind::Plus) || scan.at(TokenKind::Minus) || scan.at(TokenKind::Tilde) ||
           scan.at(TokenKind::Bang)) {
        scan.advance();
    }
    bool ok = false;
    if (scan.at(TokenKind::Integer) || scan.at(TokenKind::FloatLiteral) ||
        scan.at(TokenKind::True) || scan.at(TokenKind::False)) {
        scan.advance();
        ok = true;
    } else if (scan.at(TokenKind::Identifier)) {
        scan.advance();
        while (scan.at(TokenKind::Dot)) {
            scan.advance();
            if (!scan.at(TokenKind::Identifier)) return false;
            scan.advance();
        }
        ok = true;
    } else if (scan.at(TokenKind::LParen)) {
        scan.advance();
        if (!scanConstExpressionLookahead(scan, 1, true)) return false;
        if (!scan.at(TokenKind::RParen)) return false;
        scan.advance();
        ok = true;
    }
    if (!ok) return false;
    if (extended) {
        while (scan.at(TokenKind::As)) {
            scan.advance();
            if (!scan.at(TokenKind::Identifier)) return false;
            scan.advance();
        }
    }
    return true;
}

bool scanConstExprTailLookahead(TypeLookaheadState& scan, int minPrec, bool extended) {
    while (true) {
        const int prec = constArgPrecedence(scan.kind(), extended);
        if (prec < minPrec) return true;
        scan.advance();
        if (!scanConstExpressionLookahead(scan, prec + 1, extended)) return false;
    }
}

bool scanConstExpressionLookahead(TypeLookaheadState& scan, int minPrec, bool extended) {
    if (!scanConstUnaryLookahead(scan, extended)) return false;
    if (!scanConstExprTailLookahead(scan, minPrec, extended)) return false;
    if (extended && minPrec == 1 && scan.at(TokenKind::Question)) {
        scan.advance();
        if (!scanConstExpressionLookahead(scan, 1, true)) return false;
        if (!scan.at(TokenKind::Colon)) return false;
        scan.advance();
        if (!scanConstExpressionLookahead(scan, 1, true)) return false;
    }
    return true;
}

bool scanTypeArgumentListLookahead(TypeLookaheadState& scan) {
    if (!scan.at(TokenKind::Lt)) return false;
    scan.advance();
    if (scan.atClosingGt()) return scan.consumeClosingGt();
    for (;;) {
        const bool startsConstExpr = startsConstArgExpressionToken(scan.kind());
        if (startsConstExpr) {
            if (!scanConstExpressionLookahead(scan, 1, false)) return false;
        } else {
            if (!scanTypeLookahead(scan)) return false;
            if (constArgPrecedence(scan.kind(), false) > 0 &&
                !scanConstExprTailLookahead(scan, 1, false)) {
                return false;
            }
        }
        if (scan.at(TokenKind::Comma)) {
            scan.advance();
            if (scan.atClosingGt() || scan.at(TokenKind::End)) return false;
            continue;
        }
        break;
    }
    return scan.consumeClosingGt();
}

bool looksLikeMalformedGenericVarDecl(const std::vector<Token>& tokens, std::size_t ltPos,
                                      bool requireInit) {
    int parens = 0;
    int brackets = 0;
    bool sawCast = false;
    TokenKind previous = TokenKind::End;
    const auto endsValue = [](TokenKind kind) {
        return kind == TokenKind::Identifier || kind == TokenKind::Integer ||
               kind == TokenKind::FloatLiteral || kind == TokenKind::True ||
               kind == TokenKind::False || kind == TokenKind::RParen ||
               kind == TokenKind::RBracket;
    };
    for (std::size_t i = ltPos + 1; i < tokens.size(); ++i) {
        const TokenKind kind = tokens[i].kind;
        if (kind == TokenKind::End) return false;
        if (parens == 0 && brackets == 0) {
            if (kind == TokenKind::Semicolon || kind == TokenKind::LBrace ||
                kind == TokenKind::RBrace || kind == TokenKind::Arrow ||
                kind == TokenKind::Eq) {
                return false;
            }
            if ((kind == TokenKind::Gt || kind == TokenKind::GtGt) &&
                i + 2 < tokens.size() && tokens[i + 1].kind == TokenKind::Identifier &&
                isDeclarationNameFollower(tokens[i + 2].kind)) {
                const TokenKind follower = tokens[i + 2].kind;
                if (requireInit && follower != TokenKind::Eq) return false;
                if (sawCast && follower != TokenKind::Eq) return false;
                return true;
            }
            if (kind == TokenKind::Comma) {
                previous = kind;
                continue;
            }
        }
        switch (kind) {
            case TokenKind::LParen:
                if (endsValue(previous)) return false;
                ++parens;
                break;
            case TokenKind::RParen:
                if (parens == 0) return false;
                --parens;
                break;
            case TokenKind::LBracket:
                if (endsValue(previous)) return false;
                ++brackets;
                break;
            case TokenKind::RBracket:
                if (brackets == 0) return false;
                --brackets;
                break;
            case TokenKind::Semicolon:
                if (brackets == 0) return false;
                break;
            case TokenKind::Identifier:
            case TokenKind::Integer:
            case TokenKind::FloatLiteral:
            case TokenKind::True:
            case TokenKind::False:
            case TokenKind::Dot:
            case TokenKind::Plus:
            case TokenKind::Minus:
            case TokenKind::Star:
            case TokenKind::Slash:
            case TokenKind::Percent:
            case TokenKind::Amp:
            case TokenKind::Pipe:
            case TokenKind::Caret:
            case TokenKind::Tilde:
            case TokenKind::Bang:
            case TokenKind::AmpAmp:
            case TokenKind::PipePipe:
            case TokenKind::EqEq:
            case TokenKind::BangEq:
            case TokenKind::Lt:
            case TokenKind::Le:
            case TokenKind::Gt:
            case TokenKind::Ge:
            case TokenKind::LtLt:
            case TokenKind::GtGt:
            case TokenKind::Question:
            case TokenKind::Colon:
                break;
            case TokenKind::As:
                sawCast = true;
                break;
            default:
                return false;
        }
        previous = kind;
    }
    return false;
}

bool looksLikeGenericVarDecl(const std::vector<Token>& tokens, std::size_t start) {
    std::size_t j = 1;
    while (start + j + 1 < tokens.size() && tokens[start + j].kind == TokenKind::Dot &&
           tokens[start + j + 1].kind == TokenKind::Identifier) {
        j += 2;
    }
    const std::size_t pathEnd = start + j;
    if (pathEnd >= tokens.size()) return false;
    if (tokens[pathEnd].kind == TokenKind::Lt) {
        TypeLookaheadState scan{tokens, pathEnd, false};
        const bool scanned = scanTypeArgumentListLookahead(scan);
        if (scanned && scan.at(TokenKind::Identifier)) {
            scan.advance();
            if (scan.at(TokenKind::Eq)) return true;
            if (isDeclarationNameFollower(scan.kind())) return false;
            return looksLikeMalformedGenericVarDecl(tokens, pathEnd, true);
        }
        return looksLikeMalformedGenericVarDecl(tokens, pathEnd, false);
    }
    return tokens[pathEnd].kind == TokenKind::Identifier;
}

bool scanTypeLookahead(TypeLookaheadState& scan) {
    if (scan.at(TokenKind::LBracket)) {
        scan.advance();
        if (!scanTypeLookahead(scan)) return false;
        const bool separated = scan.at(TokenKind::Semicolon);
        if (separated) scan.advance();
        while (!scan.at(TokenKind::RBracket)) {
            if (scan.at(TokenKind::End) || scan.at(TokenKind::LBrace) || scan.at(TokenKind::RBrace) ||
                scan.at(TokenKind::Semicolon) || scan.at(TokenKind::Eq)) return false;
            if (separated && scan.at(TokenKind::Identifier) && scan.pos + 1 < scan.tokens.size() &&
                scan.tokens[scan.pos + 1].kind == TokenKind::Eq) return true;
            scan.advance();
        }
        scan.advance();
        return true;
    }
    if (!scan.at(TokenKind::Identifier)) return false;
    scan.advance();
    while (scan.at(TokenKind::Dot)) {
        scan.advance();
        if (!scan.at(TokenKind::Identifier)) return false;
        scan.advance();
    }
    if (scan.at(TokenKind::Lt)) {
        if (!scanTypeArgumentListLookahead(scan)) return false;
    }
    return true;
}

bool looksLikeOperatorDeclarationAt(const std::vector<Token>& tokens, std::size_t start,
                                    std::size_t* kwPos = nullptr) {
    TypeLookaheadState scan{tokens, start, false};
    if (!scanTypeLookahead(scan)) return false;
    if (scan.pos >= tokens.size()) return false;
    if (!(tokens[scan.pos].kind == TokenKind::Identifier &&
          tokens[scan.pos].text == "operator")) {
        return false;
    }
    const std::size_t afterKw = scan.pos + 1;
    if (afterKw >= tokens.size()) return false;
    const TokenKind next = tokens[afterKw].kind;
    if (next == TokenKind::LParen || next == TokenKind::End || next == TokenKind::Semicolon ||
        next == TokenKind::Eq || next == TokenKind::Comma || next == TokenKind::Colon ||
        next == TokenKind::RParen) {
        return false;
    }
    if (next == TokenKind::Lt &&
        (afterKw + 1 >= tokens.size() || tokens[afterKw + 1].kind != TokenKind::LParen)) {
        return false;
    }
    if (kwPos) *kwPos = scan.pos;
    return true;
}

bool looksLikeTypedName(const std::vector<Token>& tokens, std::size_t start) {
    TypeLookaheadState scan{tokens, start, false};
    if (!scanTypeLookahead(scan)) return false;
    return scan.at(TokenKind::Identifier);
}

enum class MemberShape { Invalid, FieldLike, Method };

MemberShape scanMemberShape(const std::vector<Token>& tokens, std::size_t start) {
    TypeLookaheadState scan{tokens, start, false};
    if (!scanTypeLookahead(scan)) return MemberShape::Invalid;
    if (!scan.at(TokenKind::Identifier)) return MemberShape::Invalid;
    scan.advance();
    if (scan.at(TokenKind::LParen) || scan.at(TokenKind::Lt)) return MemberShape::Method;
    return MemberShape::FieldLike;
}

std::string rawTypeName(const Type& type) {
    return type.name.empty() ? typeName(type) : type.name;
}

}

Parser::Parser(std::vector<Token> tokens, Diagnostics& diagnostics)
    : tokens_(std::move(tokens)), diags_(diagnostics) {}

const Token& Parser::peek(std::size_t ahead) const {
    const std::size_t i = pos_ + ahead;
    return i < tokens_.size() ? tokens_[i] : tokens_.back();
}

const Token& Parser::advance() {
    const Token& t = peek();
    if (pos_ + 1 < tokens_.size()) ++pos_;
    return t;
}

bool Parser::at(TokenKind kind) const { return peek().kind == kind; }
bool Parser::match(TokenKind kind) {
    if (!at(kind)) return false;
    advance();
    return true;
}
bool Parser::atEnd() const { return at(TokenKind::End); }

void Parser::errorAt(const Token& tok, const std::string& code, const std::string& message) {
    diags_.error(tok.loc, code, message);
}

void Parser::errorHere(const std::string& code, const std::string& message) {
    diags_.error(peek().loc, code, message);
}

Token Parser::expect(TokenKind kind, const std::string& what) {
    if (at(kind)) return advance();
    Token synthetic;
    synthetic.kind = kind;
    synthetic.loc = peek().loc;
    diags_.error(peek().loc, "E0200", "expected " + what);
    return synthetic;
}

std::string Parser::parseQualifiedName() {
    std::string result;
    if (!at(TokenKind::Identifier)) {
        errorHere("E0202", "expected identifier");
        return result;
    }
    result = advance().text;
    while (match(TokenKind::Dot)) {
        if (!at(TokenKind::Identifier)) {
            errorHere("E0202", "expected identifier after '.'");
            break;
        }
        result += ".";
        result += advance().text;
    }
    return result;
}

template <typename Pred>
bool exprHasVarMatching(const Expr& e, Pred pred) {
    if (e.kind == Expr::Kind::Var && pred(e.name)) return true;
    if (e.a && exprHasVarMatching(*e.a, pred)) return true;
    if (e.b && exprHasVarMatching(*e.b, pred)) return true;
    if (e.c && exprHasVarMatching(*e.c, pred)) return true;
    for (const auto& arg : e.args) {
        if (arg && exprHasVarMatching(*arg, pred)) return true;
    }
    for (const auto& arm : e.matchArms) {
        if (arm.guard && exprHasVarMatching(*arm.guard, pred)) return true;
        if (arm.body && exprHasVarMatching(*arm.body, pred)) return true;
    }
    return false;
}

Type Parser::parseType() {
    if (match(TokenKind::LBracket)) {
        Type element = parseType();
        if (!match(TokenKind::Semicolon)) {
            errorHere("E0700", "expected ';' before array length");
            while (!atEnd() && !at(TokenKind::RBracket) && !at(TokenKind::RBrace) && !at(TokenKind::Semicolon)) advance();
            match(TokenKind::RBracket);
            return Type::Error;
        }
        auto lengthExpr = parseExpr();
        if (!match(TokenKind::RBracket)) {
            errorHere("E0700", "expected ']' after array length");
            return Type::Error;
        }
        if (!lengthExpr || element == Type::Error) return Type::Error;
        Type array = Type::arrayType(std::move(element), 0);
        array.arrayLengthExpr = std::shared_ptr<Expr>(lengthExpr.release());
        array.arrayLengthHasConstParam = exprUsesActiveConstParam(*array.arrayLengthExpr);
        return array;
    }
    if (!at(TokenKind::Identifier)) {
        errorHere("E0203", "expected type name");
        return Type::Error;
    }
    const Token tok = advance();
    if (tok.text == "i32") return Type::I32;
    if (tok.text == "f32") return Type::F32;
    if (tok.text == "f64") return Type::F64;
    if (tok.text == "i64" || tok.text == "isize") return Type::I64;
    if (tok.text == "u32") return Type::U32;
    if (tok.text == "u64" || tok.text == "usize") return Type::U64;
    if (tok.text == "bool") return Type::Bool;
    if (tok.text == "void") return Type::Void;
    if (tok.text == "str") return Type::Str;
    if (tok.text == "buffer") return Type::Buffer;
    if (tok.text == "string") {
        errorAt(tok, "E0204", "type '" + tok.text + "' is not supported in this compiler slice");
        return Type::Error;
    }
    std::string name = tok.text;
    bool qualified = false;
    while (match(TokenKind::Dot)) {
        if (!at(TokenKind::Identifier)) {
            errorHere("E0202", "expected identifier after '.'");
            return Type::Error;
        }
        name += ".";
        name += advance().text;
        qualified = true;
    }
    std::vector<Type> typeArgs;
    bool hasExplicitTypeArgs = false;
    if (at(TokenKind::Lt)) {
        hasExplicitTypeArgs = true;
        parseTypeArgumentList(typeArgs);
    }
    if (!qualified && !hasExplicitTypeArgs && isActiveConstParam(name)) {
        return Type::constParam(name);
    }
    if (!qualified && !hasExplicitTypeArgs && isActiveTypeParam(name)) {
        return Type::typeParam(name);
    }
    Type result = Type::structType(-1, std::move(name));
    result.typeArgs = std::move(typeArgs);
    result.hasExplicitTypeArgs = hasExplicitTypeArgs;
    return result;
}

int Parser::constArgPrecedence(TokenKind kind, bool extended) const {
    return ::nife::constArgPrecedence(kind, extended);
}

std::unique_ptr<Expr> Parser::parseConstArgBinary(int minPrec, bool extended) {
    auto lhs = parseConstArgUnary(extended);
    if (!lhs) return nullptr;
    return parseConstArgExpressionFrom(std::move(lhs), minPrec, extended);
}

std::unique_ptr<Expr> Parser::parseConstArgExpression(int minPrec, bool extended) {
    if (extended && minPrec == 1) {
        auto cond = parseConstArgBinary(1, true);
        if (!cond) return nullptr;
        if (match(TokenKind::Question)) {
            auto thenExpr = parseConstArgExpression(1, true);
            if (!thenExpr) return nullptr;
            if (!match(TokenKind::Colon)) {
                errorHere("E0901", "expected ':' in constant conditional expression");
                return nullptr;
            }
            auto elseExpr = parseConstArgExpression(1, true);
            if (!elseExpr) return nullptr;
            auto ternary = makeExpr(Expr::Kind::Ternary, cond->loc);
            ternary->a = std::move(cond);
            ternary->b = std::move(thenExpr);
            ternary->c = std::move(elseExpr);
            return ternary;
        }
        return cond;
    }
    auto lhs = parseConstArgUnary(extended);
    if (!lhs) return nullptr;
    return parseConstArgExpressionFrom(std::move(lhs), minPrec, extended);
}

std::unique_ptr<Expr> Parser::parseConstArgExpressionFrom(std::unique_ptr<Expr> lhs, int minPrec,
                                                           bool extended) {
    while (lhs) {
        const int prec = constArgPrecedence(peek().kind, extended);
        if (prec < minPrec) break;
        const Token op = advance();
        auto rhs = parseConstArgExpression(prec + 1, extended);
        if (!rhs) return nullptr;
        auto combined = makeExpr(Expr::Kind::Binary, op.loc);
        combined->op = op.kind;
        combined->a = std::move(lhs);
        combined->b = std::move(rhs);
        lhs = std::move(combined);
    }
    return lhs;
}

std::unique_ptr<Expr> Parser::parseConstArgUnary(bool extended) {
    if (at(TokenKind::Plus) || at(TokenKind::Minus) || at(TokenKind::Tilde) ||
        at(TokenKind::Bang)) {
        const Token op = advance();
        auto operand = parseConstArgUnary(extended);
        if (!operand) return nullptr;
        auto unary = makeExpr(Expr::Kind::Unary, op.loc);
        unary->op = op.kind;
        unary->a = std::move(operand);
        return unary;
    }
    auto primary = parseConstArgPrimary(extended);
    if (!primary) return nullptr;
    if (extended) {
        while (at(TokenKind::As)) {
            const Token op = advance();
            const Type target = parseConstArgCastType();
            if (target == Type::Error) return nullptr;
            auto cast = makeExpr(Expr::Kind::Cast, op.loc);
            cast->a = std::move(primary);
            cast->castType = target;
            primary = std::move(cast);
        }
    }
    return primary;
}

Type Parser::parseConstArgCastType() {
    if (!at(TokenKind::Identifier)) {
        errorHere("E0901", "expected numeric scalar type after 'as' in constant expression");
        return Type::Error;
    }
    const Token tok = advance();
    if (tok.text == "i32") return Type::I32;
    if (tok.text == "i64" || tok.text == "isize") return Type::I64;
    if (tok.text == "u32") return Type::U32;
    if (tok.text == "u64" || tok.text == "usize") return Type::U64;
    if (tok.text == "f32") return Type::F32;
    if (tok.text == "f64") return Type::F64;
    errorAt(tok, "E0901", "cast target '" + tok.text +
                              "' in constant expression must be a numeric scalar type");
    while (match(TokenKind::Dot)) {
        if (!at(TokenKind::Identifier)) break;
        advance();
    }
    return Type::Error;
}

std::unique_ptr<Expr> Parser::parseConstArgPrimary(bool extended) {
    (void)extended;
    if (at(TokenKind::Integer)) {
        const Token lit = advance();
        auto e = makeExpr(Expr::Kind::IntLit, lit.loc);
        e->intValue = lit.intValue;
        e->intOverflow = lit.intOverflow;
        return e;
    }
    if (at(TokenKind::FloatLiteral)) {
        const Token lit = advance();
        auto e = makeExpr(Expr::Kind::FloatLit, lit.loc);
        e->name = lit.text;
        return e;
    }
    if (at(TokenKind::True) || at(TokenKind::False)) {
        const Token tok = advance();
        auto e = makeExpr(Expr::Kind::BoolLit, tok.loc);
        e->boolValue = tok.kind == TokenKind::True;
        return e;
    }
    if (at(TokenKind::Identifier)) {
        const Token id = advance();
        auto current = makeExpr(Expr::Kind::Var, id.loc);
        current->name = id.text;
        while (match(TokenKind::Dot)) {
            if (!at(TokenKind::Identifier)) {
                errorHere("E0901", "expected identifier after '.' in constant expression");
                return nullptr;
            }
            const Token part = advance();
            auto member = makeExpr(Expr::Kind::Member, part.loc);
            member->name = part.text;
            member->a = std::move(current);
            current = std::move(member);
        }
        return current;
    }
    if (match(TokenKind::LParen)) {
        auto inner = parseConstArgExpression(1, true);
        if (!inner) {
            while (!atEnd() && !at(TokenKind::RParen) && !at(TokenKind::Comma) &&
                   !atTypeClosingGt() && !at(TokenKind::RBrace) && !at(TokenKind::Semicolon)) {
                advance();
            }
            match(TokenKind::RParen);
            return nullptr;
        }
        if (!match(TokenKind::RParen)) {
            errorHere("E0901", "expected ')' in constant expression");
            return nullptr;
        }
        return inner;
    }
    errorHere("E0901", "expected constant expression in generic argument");
    return nullptr;
}

std::unique_ptr<Expr> Parser::constArgExprFromType(const Type& type) const {
    if (type.isConstParam()) {
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Kind::Var;
        e->loc = peek().loc;
        e->name = type.name;
        return e;
    }
    if (type.kind == Type::Kind::Struct && type.structId < 0 && !type.hasTypeArgs() &&
        !type.name.empty()) {
        std::size_t start = 0;
        bool first = true;
        std::unique_ptr<Expr> current;
        while (start <= type.name.size()) {
            const std::size_t dot = type.name.find('.', start);
            const std::string part = type.name.substr(
                start, dot == std::string::npos ? std::string::npos : dot - start);
            auto node = std::make_unique<Expr>();
            node->loc = peek().loc;
            if (first) {
                node->kind = Expr::Kind::Var;
                node->name = part;
                current = std::move(node);
                first = false;
            } else {
                node->kind = Expr::Kind::Member;
                node->name = part;
                node->a = std::move(current);
                current = std::move(node);
            }
            if (dot == std::string::npos) break;
            start = dot + 1;
        }
        return current;
    }
    if (type.isConstInt()) {
        auto e = std::make_unique<Expr>();
        e->loc = peek().loc;
        if (type.constValue < 0) {
            e->kind = Expr::Kind::Unary;
            e->op = TokenKind::Minus;
            auto magnitude = std::make_unique<Expr>();
            magnitude->kind = Expr::Kind::IntLit;
            magnitude->loc = peek().loc;
            magnitude->intValue = static_cast<std::uint64_t>(-(type.constValue + 1)) + 1ULL;
            e->a = std::move(magnitude);
        } else {
            e->kind = Expr::Kind::IntLit;
            e->intValue = static_cast<std::uint64_t>(type.constValue);
        }
        return e;
    }
    return nullptr;
}

Type Parser::constArgTypeFromExpr(std::unique_ptr<Expr> expr) const {
    if (!expr) return Type::Error;
    if (expr->kind == Expr::Kind::IntLit && !expr->intOverflow &&
        expr->intValue <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
        return Type::constInt(static_cast<std::int64_t>(expr->intValue));
    }
    if (expr->kind == Expr::Kind::Unary && expr->op == TokenKind::Minus && expr->a &&
        expr->a->kind == Expr::Kind::IntLit && !expr->a->intOverflow &&
        expr->a->intValue <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
        return Type::constInt(-static_cast<std::int64_t>(expr->a->intValue));
    }
    const bool hasParam = exprUsesActiveConstParam(*expr);
    return Type::constExpr(std::shared_ptr<Expr>(expr.release()), hasParam);
}

void Parser::parseTypeArgumentList(std::vector<Type>& typeArgs) {
    advance();
    const auto recoverConstArg = [&]() {
        int depth = 0;
        while (!atEnd()) {
            if (at(TokenKind::LParen)) {
                ++depth;
                advance();
                continue;
            }
            if (at(TokenKind::RParen)) {
                if (depth == 0) break;
                --depth;
                advance();
                continue;
            }
            if (depth == 0 &&
                (at(TokenKind::Comma) || atTypeClosingGt() || at(TokenKind::Semicolon) ||
                 at(TokenKind::RBrace) || at(TokenKind::LBrace) || at(TokenKind::Pipe) ||
                 at(TokenKind::If) || at(TokenKind::Arrow))) {
                break;
            }
            advance();
        }
    };
    const auto rejectUnparenthesized = [&]() -> bool {
        if (!isUnparenthesizedConstArgOperator(peek().kind)) return false;
        const Token op = peek();
        errorAt(op, "E0901", "constant expression operator '" + op.text +
                                  "' must be parenthesized in generic arguments");
        recoverConstArg();
        return true;
    };
    const auto atDeclarationName = [&]() {
        return at(TokenKind::Identifier) && isDeclarationNameFollower(peek(1).kind);
    };
    const auto findMalformedGtClose = [&](std::size_t start) -> std::size_t {
        std::size_t p = start;
        while (p < tokens_.size() &&
               (tokens_[p].kind == TokenKind::Gt || tokens_[p].kind == TokenKind::GtGt)) {
            ++p;
        }
        int parens = 0;
        int brackets = 0;
        for (; p < tokens_.size(); ++p) {
            const TokenKind kind = tokens_[p].kind;
            if (kind == TokenKind::End || kind == TokenKind::Semicolon ||
                kind == TokenKind::LBrace || kind == TokenKind::RBrace ||
                kind == TokenKind::Arrow || kind == TokenKind::Eq) {
                return 0;
            }
            if (kind == TokenKind::LParen) {
                ++parens;
                continue;
            }
            if (kind == TokenKind::RParen) {
                if (parens == 0) return 0;
                --parens;
                continue;
            }
            if (kind == TokenKind::LBracket) {
                ++brackets;
                continue;
            }
            if (kind == TokenKind::RBracket) {
                if (brackets > 0) --brackets;
                continue;
            }
            if (parens == 0 && brackets == 0) {
                if (kind == TokenKind::Comma) return 0;
                if (kind == TokenKind::Identifier && p + 1 < tokens_.size() &&
                    isDeclarationNameFollower(tokens_[p + 1].kind)) {
                    return 0;
                }
                if (kind == TokenKind::Gt && p + 2 < tokens_.size() &&
                    tokens_[p + 1].kind == TokenKind::Identifier &&
                    isDeclarationNameFollower(tokens_[p + 2].kind)) {
                    return p + 1;
                }
            }
        }
        return 0;
    };
    bool parsedConstExprArg = false;
    bool consumedClosing = false;
    if (!atTypeClosingGt()) {
        for (;;) {
            if (consumedClosing) break;
            const bool startsConstExpr = startsConstArgExpressionToken(peek().kind);
            if (!at(TokenKind::Identifier) && !at(TokenKind::LBracket) && !startsConstExpr) {
                errorHere("E0203", "expected type name");
                while (!atEnd() && !at(TokenKind::Comma) && !atTypeClosingGt() &&
                       !at(TokenKind::Semicolon) && !at(TokenKind::RParen) &&
                       !at(TokenKind::RBrace) && !at(TokenKind::LBrace) &&
                       !at(TokenKind::Pipe) && !at(TokenKind::If) && !at(TokenKind::Arrow)) {
                    advance();
                }
            } else if (startsConstExpr) {
                auto expr = parseConstArgExpression(1);
                if (!expr) {
                    recoverConstArg();
                    typeArgs.push_back(Type::Error);
                } else if (rejectUnparenthesized()) {
                    typeArgs.push_back(Type::Error);
                } else {
                    parsedConstExprArg = true;
                    Type arg = constArgTypeFromExpr(std::move(expr));
                    if (arg != Type::Error) typeArgs.push_back(std::move(arg));
                }
            } else if (at(TokenKind::Identifier)) {
                bool handled = false;
                std::size_t j = 1;
                while (peek(j).kind == TokenKind::Dot &&
                       peek(j + 1).kind == TokenKind::Identifier) {
                    j += 2;
                }
                if (peek(j).kind == TokenKind::Lt) {
                    TypeLookaheadState probe{tokens_, pos_, false};
                    if (scanTypeLookahead(probe) && !probe.at(TokenKind::Comma) &&
                        !probe.atClosingGt()) {
                        const Token lt = tokens_[pos_ + j];
                        errorAt(lt, "E0901",
                                "constant expression operator '<' must be parenthesized in generic arguments");
                        pos_ = probe.pos;
                        if (!at(TokenKind::LParen) && !at(TokenKind::RParen) &&
                            !at(TokenKind::Comma) && !atTypeClosingGt() &&
                            !at(TokenKind::Semicolon) && !at(TokenKind::RBrace) &&
                            !at(TokenKind::LBrace) && !atDeclarationName()) {
                            while (!atEnd() && !at(TokenKind::LParen) &&
                                   !at(TokenKind::RParen) && !at(TokenKind::Comma) &&
                                   !at(TokenKind::Semicolon) && !at(TokenKind::RBrace) &&
                                   !at(TokenKind::LBrace) && !atDeclarationName()) {
                                advance();
                            }
                        }
                        typeArgs.push_back(Type::Error);
                        consumedClosing = true;
                        handled = true;
                    }
                }
                if (!handled) {
                    Type parsed = parseType();
                    if (rejectUnparenthesized()) {
                        parsed = Type::Error;
                    } else if (constArgPrecedence(peek().kind) > 0) {
                        auto lhs = constArgExprFromType(parsed);
                        if (!lhs) {
                            errorAt(peek(), "E0901", "invalid constant expression in generic argument");
                            recoverConstArg();
                            parsed = Type::Error;
                        } else {
                            auto expr = parseConstArgExpressionFrom(std::move(lhs), 1);
                            if (!expr) {
                                recoverConstArg();
                                parsed = Type::Error;
                            } else if (rejectUnparenthesized()) {
                                parsed = Type::Error;
                            } else {
                                parsedConstExprArg = true;
                                parsed = constArgTypeFromExpr(std::move(expr));
                            }
                        }
                    }
                    typeArgs.push_back(std::move(parsed));
                }
            } else {
                typeArgs.push_back(parseType());
            }
            if (match(TokenKind::Comma)) {
                if (atTypeClosingGt()) {
                    errorHere("E0203", "expected type name after ','");
                    break;
                }
                if (atEnd()) break;
                continue;
            }
            break;
        }
    }
    if (!consumedClosing && parsedConstExprArg && atTypeClosingGt()) {
        const std::size_t after = findMalformedGtClose(pos_ + 1);
        if (after != 0) {
            const Token op = peek();
            const std::string spelling = op.kind == TokenKind::GtGt ? ">>" : ">";
            errorAt(op, "E0901", "constant expression operator '" + spelling +
                                      "' must be parenthesized in generic arguments");
            pos_ = after;
            consumedClosing = true;
        }
    }
    if (!consumedClosing && !matchTypeClosingGt()) {
        errorHere("E0200", "expected '>' after type arguments");
    }
}

bool Parser::atTypeClosingGt() const {
    return at(TokenKind::Gt) || at(TokenKind::GtGt);
}

bool Parser::matchTypeClosingGt() {
    if (at(TokenKind::Gt)) {
        advance();
        return true;
    }
    if (at(TokenKind::GtGt)) {
        Token& tok = tokens_[pos_];
        tok.kind = TokenKind::Gt;
        tok.text = ">";
        return true;
    }
    return false;
}

bool Parser::atTurbofish() const {
    return at(TokenKind::ColonColon) && peek(1).kind == TokenKind::Lt;
}

std::vector<Type> Parser::parseTurbofish() {
    advance();
    std::vector<Type> typeArgs;
    parseTypeArgumentList(typeArgs);
    const TokenKind next = peek().kind;
    if (next == TokenKind::Gt) {
        errorHere("E0901",
                  "constant expression operator '>>' must be parenthesized in generic arguments");
        while (!atEnd() && !at(TokenKind::LParen) && !at(TokenKind::RParen) &&
               !at(TokenKind::Comma) && !at(TokenKind::Semicolon) &&
               !at(TokenKind::RBrace) && !at(TokenKind::LBrace)) {
            advance();
        }
    } else if (next == TokenKind::Integer || next == TokenKind::FloatLiteral ||
               next == TokenKind::True || next == TokenKind::False ||
               next == TokenKind::Identifier || next == TokenKind::This ||
               next == TokenKind::Minus || next == TokenKind::Plus ||
               next == TokenKind::Bang || next == TokenKind::Tilde) {
        errorHere("E0901", "constant expression operator '>' must be parenthesized in generic arguments");
        while (!atEnd() && !at(TokenKind::LParen) && !at(TokenKind::RParen) &&
               !at(TokenKind::Comma) && !at(TokenKind::Semicolon) &&
               !at(TokenKind::RBrace) && !at(TokenKind::LBrace)) {
            advance();
        }
    } else if (next == TokenKind::LParen) {
        std::size_t p = pos_;
        int parens = 0;
        for (; p < tokens_.size(); ++p) {
            const TokenKind kind = tokens_[p].kind;
            if (kind == TokenKind::LParen) {
                ++parens;
                continue;
            }
            if (kind == TokenKind::RParen) {
                if (parens > 0) --parens;
                if (parens == 0) {
                    ++p;
                    break;
                }
                continue;
            }
            if (kind == TokenKind::End || kind == TokenKind::Semicolon ||
                kind == TokenKind::LBrace || kind == TokenKind::RBrace) {
                break;
            }
        }
        if (p + 2 < tokens_.size() && tokens_[p].kind == TokenKind::Gt &&
            tokens_[p + 1].kind == TokenKind::LParen &&
            tokens_[p + 2].kind == TokenKind::RParen) {
            errorAt(tokens_[p], "E0901",
                    "constant expression operator '>' must be parenthesized in generic arguments");
            pos_ = p + 1;
        }
    }
    return typeArgs;
}

void Parser::parseTypeParameterList(std::vector<TypeParam>& typeParams) {
    expect(TokenKind::Lt, "'<' before type parameter list");
    if (at(TokenKind::Gt)) {
        errorHere("E0501", "type parameter list cannot be empty");
        advance();
        return;
    }
    while (!atEnd()) {
        if (!at(TokenKind::Identifier)) {
            errorHere("E0501", "expected type parameter name");
            while (!atEnd() && !at(TokenKind::Comma) && !at(TokenKind::Gt) && !at(TokenKind::GtGt) &&
                   !at(TokenKind::LBrace) && !at(TokenKind::LParen) && !at(TokenKind::Semicolon) &&
                   !at(TokenKind::RBrace) && !at(TokenKind::RParen)) {
                advance();
            }
            if (at(TokenKind::LBrace) || at(TokenKind::LParen) || at(TokenKind::Semicolon) ||
                at(TokenKind::RBrace) || at(TokenKind::RParen) || atEnd()) {
                break;
            }
        } else {
            const bool isConst =
                peek().text == "const" && peek(1).kind == TokenKind::Identifier;
            if (isConst) advance();
            const Token tok = advance();
            TypeParam param;
            param.name = tok.text;
            param.loc = tok.loc;
            param.isConst = isConst;
            if (isConst) {
                if (!match(TokenKind::Colon)) {
                    errorAt(tok, "E0900", "const parameter '" + param.name +
                                               "' requires ': i32'");
                    param.constType = Type::Error;
                } else {
                    param.constType = parseType();
                }
            } else if (match(TokenKind::Colon)) {
                for (;;) {
                    if (!at(TokenKind::Identifier)) {
                        errorHere("E0501", "expected interface name in type parameter bounds");
                        while (!atEnd() && !at(TokenKind::Comma) && !at(TokenKind::Gt) &&
                               !at(TokenKind::GtGt) && !at(TokenKind::Plus) &&
                               !at(TokenKind::LBrace) && !at(TokenKind::LParen) &&
                               !at(TokenKind::Semicolon) && !at(TokenKind::RBrace) &&
                               !at(TokenKind::RParen)) {
                            advance();
                        }
                        if (match(TokenKind::Plus)) continue;
                        break;
                    }
                    const SourceLoc boundLoc = peek().loc;
                    Type boundType = parseType();
                    if (boundType != Type::Error) {
                        TypeBound bound;
                        bound.rawName = rawTypeName(boundType);
                        bound.loc = boundLoc;
                        bound.type = std::move(boundType);
                        param.bounds.push_back(std::move(bound));
                    }
                    if (match(TokenKind::Plus)) continue;
                    break;
                }
            }
            typeParams.push_back(std::move(param));
        }
        if (match(TokenKind::Comma)) {
            if (at(TokenKind::Gt) || at(TokenKind::GtGt)) {
                errorHere("E0501", "expected type parameter name after ','");
                break;
            }
            if (at(TokenKind::LBrace) || at(TokenKind::LParen) || at(TokenKind::Semicolon) ||
                atEnd()) {
                errorHere("E0501", "expected type parameter name after ','");
                break;
            }
            continue;
        }
        if (at(TokenKind::Gt) || at(TokenKind::GtGt)) break;
        if (at(TokenKind::LBrace) || at(TokenKind::LParen) || at(TokenKind::Semicolon) ||
            at(TokenKind::RBrace) || at(TokenKind::RParen) || atEnd()) {
            break;
        }
        errorHere("E0501", "expected ',' or '>' in type parameter list");
        while (!atEnd() && !at(TokenKind::Gt) && !at(TokenKind::GtGt) &&
               !at(TokenKind::LBrace) && !at(TokenKind::LParen) && !at(TokenKind::Semicolon) &&
               !at(TokenKind::RBrace) && !at(TokenKind::RParen)) {
            advance();
        }
        break;
    }
    if (at(TokenKind::GtGt)) {
        errorHere("E0501", "malformed type parameter list");
        Token& tok = tokens_[pos_];
        tok.kind = TokenKind::Gt;
        tok.text = ">";
    } else if (at(TokenKind::Gt)) {
        advance();
    } else {
        errorHere("E0200", "expected '>' after type parameter list");
    }
}

void Parser::applyTypeParams(Type& type, const std::vector<TypeParam>& typeParams) {
    if (type.isArray() && type.arrayLengthExpr &&
        exprUsesConstParam(*type.arrayLengthExpr, typeParams)) {
        type.arrayLengthHasConstParam = true;
    }
    if (type.isConstExpr() && type.constArgExpr &&
        exprUsesConstParam(*type.constArgExpr, typeParams)) {
        type.constArgHasConstParam = true;
    }
    if (type.kind == Type::Kind::Struct && type.structId < 0 && !type.hasTypeArgs() &&
        type.name.find('.') == std::string::npos) {
        for (const auto& param : typeParams) {
            if (param.name == type.name) {
                type = param.isConst ? Type::constParam(param.name)
                                     : Type::typeParam(param.name);
                return;
            }
        }
    }
    for (auto& arg : type.typeArgs) applyTypeParams(arg, typeParams);
}

bool Parser::isActiveTypeParam(const std::string& name) const {
    for (const auto& active : activeTypeParams_) {
        if (!active.second && active.first == name) return true;
    }
    return false;
}

bool Parser::isActiveConstParam(const std::string& name) const {
    for (const auto& active : activeTypeParams_) {
        if (active.second && active.first == name) return true;
    }
    return false;
}

bool Parser::exprUsesActiveConstParam(const Expr& expr) const {
    return exprHasVarMatching(expr, [&](const std::string& name) {
        return isActiveConstParam(name);
    });
}

bool Parser::exprUsesConstParam(const Expr& expr, const std::vector<TypeParam>& params) const {
    return exprHasVarMatching(expr, [&](const std::string& name) {
        for (const auto& param : params) {
            if (param.isConst && param.name == name) return true;
        }
        return false;
    });
}

void Parser::pushTypeParamScope(const std::vector<TypeParam>& typeParams) {
    for (const auto& param : typeParams) {
        activeTypeParams_.push_back({param.name, param.isConst});
    }
}

void Parser::popTypeParamScope(std::size_t previousSize) {
    activeTypeParams_.resize(previousSize);
}

Mode Parser::parseMode() {
    if (match(TokenKind::In)) return Mode::In;
    if (match(TokenKind::Ref)) return Mode::Ref;
    return Mode::Value;
}

std::string Parser::parseLibrary() {
    const Token tok = expect(TokenKind::StringLiteral, "library filename");
    if (tok.text.empty() || tok.text == "." || tok.text == ".." ||
        tok.text.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-+_") != std::string::npos) {
        errorAt(tok, "E0212", "invalid native library filename");
    }
    return tok.text;
}

void Parser::recoverMalformedDeclaration() {
    while (!atEnd()) {
        if (at(TokenKind::LBrace)) {
            int depth = 0;
            while (!atEnd()) {
                if (at(TokenKind::LBrace)) {
                    ++depth;
                    advance();
                } else if (at(TokenKind::RBrace)) {
                    advance();
                    if (--depth == 0) break;
                } else {
                    advance();
                }
            }
            match(TokenKind::Semicolon);
            return;
        }
        if (at(TokenKind::Semicolon)) {
            advance();
            return;
        }
        if (at(TokenKind::Public) || at(TokenKind::Private) || at(TokenKind::Export) ||
            at(TokenKind::Static) || at(TokenKind::Unsafe) || at(TokenKind::Extern) ||
            at(TokenKind::Namespace) || at(TokenKind::Using) || at(TokenKind::Struct) ||
            at(TokenKind::Enum) || at(TokenKind::Interface) || at(TokenKind::Impl)) {
            return;
        }
        if (at(TokenKind::Identifier) &&
            (peek(1).kind == TokenKind::Identifier || peek(1).kind == TokenKind::Lt)) {
            return;
        }
        advance();
    }
}

void Parser::skipNestedDeclaration() {
    const Token kw = advance();
    errorAt(kw, "E0222", "'" + kw.text + "' declarations must be top-level");
    while (!atEnd() && !at(TokenKind::LBrace) && !at(TokenKind::Semicolon) &&
           !at(TokenKind::RBrace)) {
        if (at(TokenKind::Public) || at(TokenKind::Private) || at(TokenKind::Export) ||
            at(TokenKind::Static) || at(TokenKind::Unsafe) || at(TokenKind::Extern) ||
            at(TokenKind::Namespace) || at(TokenKind::Using) || at(TokenKind::Struct) ||
            at(TokenKind::Enum) || at(TokenKind::Interface) || at(TokenKind::Impl)) {
            break;
        }
        advance();
    }
    if (at(TokenKind::LBrace)) {
        int depth = 0;
        while (!atEnd()) {
            if (at(TokenKind::LBrace)) {
                ++depth;
                advance();
            } else if (at(TokenKind::RBrace)) {
                advance();
                if (--depth == 0) break;
            } else {
                advance();
            }
        }
        match(TokenKind::Semicolon);
    } else {
        match(TokenKind::Semicolon);
    }
}

std::unique_ptr<EnumDef> Parser::parseEnum(bool isPublic,
                                           std::vector<std::unique_ptr<Function>>& functions) {
    auto def = std::make_unique<EnumDef>();
    def->isPublic = isPublic;
    def->loc = expect(TokenKind::Enum, "'enum'").loc;
    const Token nameTok = expect(TokenKind::Identifier, "enum name");
    def->name = nameTok.kind == TokenKind::Identifier ? nameTok.text : "<error>";
    if (at(TokenKind::Lt)) parseTypeParameterList(def->typeParams);
    const std::size_t scopeSize = activeTypeParams_.size();
    pushTypeParamScope(def->typeParams);
    expect(TokenKind::LBrace, "'{' after enum name");
    while (!atEnd() && !at(TokenKind::RBrace)) {
        const std::size_t before = pos_;
        if (at(TokenKind::Struct) || at(TokenKind::Enum) ||
            at(TokenKind::Interface) || at(TokenKind::Impl)) {
            skipNestedDeclaration();
            if (pos_ == before) advance();
            continue;
        }
        bool memberPublic = false;
        bool hasVisibility = false;
        Token visibilityTok;
        bool isMut = false;
        Token mutTok;
        for (;;) {
            if (at(TokenKind::Public) || at(TokenKind::Private)) {
                const Token tok = advance();
                if (!hasVisibility) {
                    visibilityTok = tok;
                    hasVisibility = true;
                }
                memberPublic = tok.kind == TokenKind::Public;
                continue;
            }
            if (at(TokenKind::Mut)) {
                const Token tok = advance();
                if (isMut) {
                    errorAt(tok, "E0408", "duplicate 'mut' modifier on enum member");
                }
                isMut = true;
                mutTok = tok;
                continue;
            }
            if (at(TokenKind::Export) || at(TokenKind::Extern) ||
                at(TokenKind::Static) || at(TokenKind::Unsafe)) {
                const Token tok = advance();
                errorAt(tok, "E0408", "'" + tok.text + "' is not a valid enum member modifier");
                if (tok.kind == TokenKind::Extern && at(TokenKind::LParen)) {
                    int depth = 0;
                    while (!atEnd()) {
                        if (at(TokenKind::LParen)) {
                            ++depth;
                            advance();
                        } else if (at(TokenKind::RParen)) {
                            advance();
                            if (--depth == 0) break;
                        } else {
                            advance();
                        }
                    }
                }
                continue;
            }
            break;
        }
        if (at(TokenKind::Struct) || at(TokenKind::Enum) ||
            at(TokenKind::Interface) || at(TokenKind::Impl)) {
            skipNestedDeclaration();
            if (pos_ == before) advance();
            continue;
        }
        if (atNestedConst()) {
            rejectNestedConst();
            if (pos_ == before) advance();
            continue;
        }
        {
            std::size_t kwPos = 0;
            if (looksLikeOperatorDeclarationAt(tokens_, pos_, &kwPos)) {
                errorAt(tokens_[kwPos], "E0480",
                        "operator declarations are only allowed at top level");
                skipOperatorDeclaration();
                if (pos_ == before) advance();
                continue;
            }
        }
        const bool memberIsMethod = looksLikeTypedName(tokens_, pos_);
        if (hasVisibility && !memberIsMethod) {
            errorAt(visibilityTok, "E0408",
                    "'" + visibilityTok.text + "' is only valid on enum methods");
        }
        if (memberIsMethod) {
            const SourceLoc memberLoc = peek().loc;
            Type memberType = parseType();
            const Token fn = expect(TokenKind::Identifier, "method name");
            const std::string memberName = fn.kind == TokenKind::Identifier ? fn.text : "<error>";
            if (!at(TokenKind::LParen) && !at(TokenKind::Lt)) {
                errorAt(fn, "E0408",
                        "enum member '" + memberName +
                            "' cannot declare fields; expected a method parameter list");
                while (!atEnd() && !at(TokenKind::Semicolon) && !at(TokenKind::Comma) &&
                       !at(TokenKind::RBrace)) {
                    advance();
                }
                if (at(TokenKind::Semicolon) || at(TokenKind::Comma)) advance();
                if (pos_ == before) advance();
                continue;
            }
            std::vector<TypeParam> ownTypeParams;
            if (at(TokenKind::Lt)) parseTypeParameterList(ownTypeParams);
            auto method = std::make_unique<Function>();
            method->isMethod = true;
            method->ownerIsEnum = true;
            method->isPublic = memberPublic;
            method->mutatesReceiver = isMut;
            method->ownerName = def->name;
            method->loc = memberLoc;
            method->name = memberName;
            method->returnType = std::move(memberType);
            method->typeParams = std::move(ownTypeParams);
            applyTypeParams(method->returnType, method->typeParams);
            Param receiver;
            Type ownerType = Type::payloadEnumType(-1, def->name);
            if (def->isGeneric()) {
                for (const auto& typeParam : def->typeParams) {
                    ownerType.typeArgs.push_back(typeParam.isConst
                                                     ? Type::constParam(typeParam.name)
                                                     : Type::typeParam(typeParam.name));
                }
            }
            receiver.type = std::move(ownerType);
            receiver.mode = isMut ? Mode::Ref : Mode::In;
            receiver.name = "this";
            receiver.loc = fn.loc;
            method->params.push_back(std::move(receiver));
            const std::size_t methodScopeSize = activeTypeParams_.size();
            pushTypeParamScope(method->typeParams);
            parseParameterList(*method);
            parseFunctionBody(*method);
            popTypeParamScope(methodScopeSize);
            match(TokenKind::Semicolon);
            if (def->isGeneric()) def->methods.push_back(std::move(method));
            else functions.push_back(std::move(method));
            if (pos_ == before) advance();
            continue;
        }
        if (!at(TokenKind::Identifier)) {
            errorAt(peek(), "E0202", "expected enum variant name");
            while (!atEnd() && !at(TokenKind::Comma) && !at(TokenKind::RBrace)) advance();
            if (match(TokenKind::Comma)) {
                if (at(TokenKind::RBrace)) break;
                continue;
            }
            break;
        }
        if (isMut) {
            errorAt(mutTok, "E0408", "'mut' is only valid on methods");
        }
        const Token vtok = advance();
        EnumVariant variant;
        variant.name = vtok.text;
        variant.loc = vtok.loc;
        if (match(TokenKind::LParen)) {
            variant.hasPayloadList = true;
            if (at(TokenKind::RParen)) {
                errorAt(peek(), "E0426", "payload variant '" + variant.name +
                                                "' must declare at least one payload type");
                advance();
            } else {
                bool stopPayload = false;
                while (!stopPayload && !atEnd()) {
                    if (at(TokenKind::Eq)) break;
                    if (!at(TokenKind::Identifier) && !at(TokenKind::LBracket)) {
                        errorAt(peek(), "E0426", "expected payload field type in variant '" +
                                                         variant.name + "'");
                        while (!atEnd() && !at(TokenKind::RParen) && !at(TokenKind::Comma) &&
                               !at(TokenKind::RBrace) && !at(TokenKind::Eq)) {
                            advance();
                        }
                        if (match(TokenKind::RParen)) break;
                        break;
                    }
                    Type payloadType = parseType();
                    variant.payloadTypes.push_back(std::move(payloadType));
                    if (match(TokenKind::Comma)) {
                        if (at(TokenKind::RParen)) {
                            errorAt(peek(), "E0426", "expected payload field type after ',' in variant '" +
                                                            variant.name + "'");
                            advance();
                            break;
                        }
                        if (at(TokenKind::RBrace) || at(TokenKind::Eq) || atEnd()) {
                            errorAt(peek(), "E0426", "expected payload field type in variant '" +
                                                             variant.name + "'");
                            break;
                        }
                        continue;
                    }
                    if (match(TokenKind::RParen)) break;
                    errorAt(peek(), "E0426", "expected ',' or ')' in payload variant '" +
                                                     variant.name + "'");
                    while (!atEnd() && !at(TokenKind::RParen) && !at(TokenKind::Comma) &&
                           !at(TokenKind::RBrace) && !at(TokenKind::Eq)) {
                        advance();
                    }
                    if (match(TokenKind::RParen)) break;
                    if (at(TokenKind::Comma) || at(TokenKind::RBrace) || at(TokenKind::Eq)) {
                        stopPayload = true;
                    }
                }
            }
        }
        if (match(TokenKind::Eq)) {
            variant.hasExplicitValue = true;
            variant.explicitValueExpr = parseExpr();
        }
        def->variants.push_back(std::move(variant));
        if (match(TokenKind::Comma)) {
            if (at(TokenKind::RBrace)) break;
            continue;
        }
        if (!at(TokenKind::RBrace)) {
            errorAt(peek(), "E0200", "expected ',' or '}' after enum variant");
            while (!atEnd() && !at(TokenKind::Comma) && !at(TokenKind::RBrace)) advance();
            match(TokenKind::Comma);
        }
        if (pos_ == before) advance();
    }
    expect(TokenKind::RBrace, "'}' after enum body");
    popTypeParamScope(scopeSize);
    match(TokenKind::Semicolon);
    return def;
}

std::unique_ptr<StructDef> Parser::parseStruct(bool isPublic,
                                               std::vector<std::unique_ptr<Function>>& functions) {
    auto def = std::make_unique<StructDef>();
    def->isPublic = isPublic;
    def->loc = expect(TokenKind::Struct, "'struct'").loc;
    const Token nameTok = expect(TokenKind::Identifier, "struct name");
    def->name = nameTok.kind == TokenKind::Identifier ? nameTok.text : "<error>";
    if (at(TokenKind::Lt)) parseTypeParameterList(def->typeParams);
    const std::size_t scopeSize = activeTypeParams_.size();
    pushTypeParamScope(def->typeParams);
    expect(TokenKind::LBrace, "'{' after struct name");
    while (!atEnd() && !at(TokenKind::RBrace)) {
        const std::size_t before = pos_;
        if (match(TokenKind::Semicolon)) continue;
        if (at(TokenKind::Struct) || at(TokenKind::Enum) ||
            at(TokenKind::Interface) || at(TokenKind::Impl)) {
            skipNestedDeclaration();
            if (pos_ == before) advance();
            continue;
        }
        bool memberPublic = false;
        bool isMut = false;
        Token mutTok;
        for (;;) {
            if (match(TokenKind::Public)) {
                memberPublic = true;
                continue;
            }
            if (match(TokenKind::Private)) {
                memberPublic = false;
                continue;
            }
            if (at(TokenKind::Mut)) {
                const Token tok = advance();
                if (isMut) {
                    errorAt(tok, "E0408", "duplicate 'mut' modifier on struct member");
                }
                isMut = true;
                mutTok = tok;
                continue;
            }
            if (at(TokenKind::Export) || at(TokenKind::Extern) ||
                at(TokenKind::Static) || at(TokenKind::Unsafe)) {
                const Token tok = advance();
                errorAt(tok, "E0408", "'" + tok.text + "' is not a valid struct member modifier");
                if (tok.kind == TokenKind::Extern && at(TokenKind::LParen)) {
                    int depth = 0;
                    while (!atEnd()) {
                        if (at(TokenKind::LParen)) {
                            ++depth;
                            advance();
                        } else if (at(TokenKind::RParen)) {
                            advance();
                            if (--depth == 0) break;
                        } else {
                            advance();
                        }
                    }
                }
                continue;
            }
            break;
        }
        if (at(TokenKind::Struct) || at(TokenKind::Enum) ||
            at(TokenKind::Interface) || at(TokenKind::Impl)) {
            skipNestedDeclaration();
            if (pos_ == before) advance();
            continue;
        }
        if (atNestedConst()) {
            rejectNestedConst();
            if (pos_ == before) advance();
            continue;
        }
        {
            std::size_t kwPos = 0;
            if (looksLikeOperatorDeclarationAt(tokens_, pos_, &kwPos)) {
                errorAt(tokens_[kwPos], "E0480",
                        "operator declarations are only allowed at top level");
                skipOperatorDeclaration();
                if (pos_ == before) advance();
                continue;
            }
        }
        const SourceLoc memberLoc = peek().loc;
        Type memberType = parseType();
        const Token fn = expect(TokenKind::Identifier, "field or method name");
        const std::string memberName = fn.kind == TokenKind::Identifier ? fn.text : "<error>";
        if (at(TokenKind::LParen) || at(TokenKind::Lt)) {
            std::vector<TypeParam> ownTypeParams;
            if (at(TokenKind::Lt)) parseTypeParameterList(ownTypeParams);
            auto method = std::make_unique<Function>();
            method->isMethod = true;
            method->isPublic = memberPublic;
            method->mutatesReceiver = isMut;
            method->ownerName = def->name;
            method->loc = memberLoc;
            method->name = memberName;
            method->returnType = std::move(memberType);
            method->typeParams = std::move(ownTypeParams);
            applyTypeParams(method->returnType, method->typeParams);
            Param receiver;
            Type ownerType = Type::structType(-1, def->name);
            if (def->isGeneric()) {
                for (const auto& typeParam : def->typeParams) {
                    ownerType.typeArgs.push_back(typeParam.isConst
                                                     ? Type::constParam(typeParam.name)
                                                     : Type::typeParam(typeParam.name));
                }
            }
            receiver.type = std::move(ownerType);
            receiver.mode = isMut ? Mode::Ref : Mode::In;
            receiver.name = "this";
            receiver.loc = fn.loc;
            method->params.push_back(std::move(receiver));
            const std::size_t methodScopeSize = activeTypeParams_.size();
            pushTypeParamScope(method->typeParams);
            parseParameterList(*method);
            parseFunctionBody(*method);
            popTypeParamScope(methodScopeSize);
            match(TokenKind::Semicolon);
            if (def->isGeneric()) def->methods.push_back(std::move(method));
            else functions.push_back(std::move(method));
            if (pos_ == before) advance();
            continue;
        }
        if (isMut) {
            errorAt(mutTok, "E0408", "'mut' is only valid on methods");
        }
        expect(TokenKind::Semicolon, "';' after field declaration");
        StructField field;
        field.isPublic = memberPublic;
        field.loc = memberLoc;
        field.type = std::move(memberType);
        field.name = memberName;
        def->fields.push_back(std::move(field));
        if (pos_ == before) advance();
    }
    expect(TokenKind::RBrace, "'}' after struct body");
    popTypeParamScope(scopeSize);
    match(TokenKind::Semicolon);
    return def;
}

std::unique_ptr<InterfaceDef> Parser::parseInterface(bool isPublic) {
    auto def = std::make_unique<InterfaceDef>();
    def->isPublic = isPublic;
    def->loc = expect(TokenKind::Interface, "'interface'").loc;
    const Token nameTok = expect(TokenKind::Identifier, "interface name");
    def->name = nameTok.kind == TokenKind::Identifier ? nameTok.text : "<error>";
    if (at(TokenKind::Lt)) parseTypeParameterList(def->typeParams);
    const std::size_t scopeSize = activeTypeParams_.size();
    pushTypeParamScope(def->typeParams);
    if (match(TokenKind::Colon)) {
        if (at(TokenKind::LBrace) || atEnd()) {
            errorHere("E0200", "expected supertrait name after ':'");
        } else {
            for (;;) {
                if (!at(TokenKind::Identifier)) {
                    errorHere("E0200", "expected supertrait name");
                    while (!atEnd() && !at(TokenKind::Comma) && !at(TokenKind::LBrace) &&
                           !at(TokenKind::RBrace) && !at(TokenKind::Semicolon) &&
                           !at(TokenKind::LParen)) {
                        advance();
                    }
                } else {
                    const SourceLoc traitLoc = peek().loc;
                    Type traitType = parseType();
                    if (traitType != Type::Error) {
                        TypeBound bound;
                        bound.rawName = rawTypeName(traitType);
                        bound.loc = traitLoc;
                        bound.type = std::move(traitType);
                        def->supertraits.push_back(std::move(bound));
                    }
                }
                if (match(TokenKind::Comma)) {
                    if (at(TokenKind::LBrace) || atEnd()) {
                        errorHere("E0200", "expected supertrait name after ','");
                        break;
                    }
                    continue;
                }
                break;
            }
        }
    }
    if (!match(TokenKind::LBrace)) {
        errorHere("E0223", "expected '{' after interface header");
        recoverMalformedDeclaration();
        popTypeParamScope(scopeSize);
        return def;
    }
    while (!atEnd() && !at(TokenKind::RBrace)) {
        const std::size_t before = pos_;
        parseInterfaceMember(*def);
        if (pos_ == before) advance();
    }
    expect(TokenKind::RBrace, "'}' after interface body");
    popTypeParamScope(scopeSize);
    match(TokenKind::Semicolon);
    return def;
}

void Parser::parseInterfaceMember(InterfaceDef& def) {
    const std::size_t before = pos_;
    if (match(TokenKind::Semicolon)) return;
    if (at(TokenKind::Struct) || at(TokenKind::Enum) ||
        at(TokenKind::Interface) || at(TokenKind::Impl)) {
        skipNestedDeclaration();
        return;
    }
    bool memberPublic = false;
    bool isMut = false;
    for (;;) {
        if (match(TokenKind::Public)) {
            memberPublic = true;
            continue;
        }
        if (at(TokenKind::Private)) {
            const Token tok = advance();
            errorAt(tok, "E0408", "'private' is not a valid interface member modifier");
            continue;
        }
        if (at(TokenKind::Mut)) {
            const Token tok = advance();
            if (isMut) {
                errorAt(tok, "E0408", "duplicate 'mut' modifier on interface member");
            }
            isMut = true;
            continue;
        }
        if (at(TokenKind::Export) || at(TokenKind::Extern) ||
            at(TokenKind::Static) || at(TokenKind::Unsafe)) {
            const Token tok = advance();
            errorAt(tok, "E0408", "'" + tok.text + "' is not a valid interface member modifier");
            if (tok.kind == TokenKind::Extern && at(TokenKind::LParen)) {
                int depth = 0;
                while (!atEnd()) {
                    if (at(TokenKind::LParen)) {
                        ++depth;
                        advance();
                    } else if (at(TokenKind::RParen)) {
                        advance();
                        if (--depth == 0) break;
                    } else {
                        advance();
                    }
                }
            }
            continue;
        }
        break;
    }
    if (at(TokenKind::Struct) || at(TokenKind::Enum) ||
        at(TokenKind::Interface) || at(TokenKind::Impl)) {
        skipNestedDeclaration();
        return;
    }
    if (atNestedConst()) {
        rejectNestedConst();
        return;
    }
    const MemberShape shape = scanMemberShape(tokens_, pos_);
    if (shape == MemberShape::FieldLike) {
        parseType();
        const Token fn = expect(TokenKind::Identifier, "member name");
        errorAt(fn, "E0408",
                "interface member '" + (fn.kind == TokenKind::Identifier ? fn.text : std::string("<error>")) +
                    "' must be a method, not a field");
        match(TokenKind::Semicolon);
        return;
    }
    if (shape == MemberShape::Invalid) {
        errorHere("E0408", "expected interface method declaration");
        while (!atEnd() && !at(TokenKind::Semicolon) && !at(TokenKind::RBrace) &&
               scanMemberShape(tokens_, pos_) != MemberShape::Method) {
            advance();
        }
        match(TokenKind::Semicolon);
        return;
    }
    const SourceLoc memberLoc = peek().loc;
    Type memberType = parseType();
    const Token fn = expect(TokenKind::Identifier, "method name");
    const std::string memberName = fn.kind == TokenKind::Identifier ? fn.text : "<error>";
    std::vector<TypeParam> ownTypeParams;
    if (at(TokenKind::Lt)) parseTypeParameterList(ownTypeParams);
    auto method = std::make_unique<Function>();
    method->isMethod = true;
    method->isPublic = memberPublic;
    method->mutatesReceiver = isMut;
    method->ownerName = def.name;
    method->interfaceName = def.name;
    method->loc = memberLoc;
    method->name = memberName;
    method->returnType = std::move(memberType);
    method->typeParams = std::move(ownTypeParams);
    applyTypeParams(method->returnType, method->typeParams);
    Param receiver;
    receiver.type = Type::typeParam("Self");
    receiver.mode = isMut ? Mode::Ref : Mode::In;
    receiver.name = "this";
    receiver.loc = fn.loc;
    method->params.push_back(std::move(receiver));
    const std::size_t methodScopeSize = activeTypeParams_.size();
    pushTypeParamScope(method->typeParams);
    parseParameterList(*method);
    if (match(TokenKind::Semicolon)) {
        method->methodKind = MethodKind::InterfaceRequired;
    } else if (at(TokenKind::Arrow) || at(TokenKind::LBrace)) {
        parseFunctionBody(*method);
        match(TokenKind::Semicolon);
        method->methodKind = MethodKind::InterfaceDefault;
    } else {
        errorHere("E0408",
                  "interface method '" + memberName + "' must end with ';' or declare a body");
        method->methodKind = MethodKind::InterfaceRequired;
    }
    popTypeParamScope(methodScopeSize);
    def.methods.push_back(std::move(method));
    if (pos_ == before) advance();
}

std::unique_ptr<ImplDef> Parser::parseImpl() {
    auto def = std::make_unique<ImplDef>();
    def->loc = expect(TokenKind::Impl, "'impl'").loc;
    if (at(TokenKind::Lt)) parseTypeParameterList(def->typeParams);
    const std::size_t scopeSize = activeTypeParams_.size();
    pushTypeParamScope(def->typeParams);
    def->interfaceLoc = peek().loc;
    if (!at(TokenKind::Identifier)) {
        errorHere("E0223", "expected interface name in impl declaration");
        recoverMalformedDeclaration();
        popTypeParamScope(scopeSize);
        return def;
    }
    def->interfaceType = parseType();
    def->interfaceName = rawTypeName(def->interfaceType);
    if (!(at(TokenKind::Identifier) && peek().text == "for")) {
        errorHere("E0223", "expected 'for' in impl declaration");
        recoverMalformedDeclaration();
        popTypeParamScope(scopeSize);
        return def;
    }
    advance();
    def->targetLoc = peek().loc;
    if (!at(TokenKind::Identifier)) {
        errorHere("E0223", "expected target type after 'for'");
        recoverMalformedDeclaration();
        popTypeParamScope(scopeSize);
        return def;
    }
    def->targetType = parseType();
    def->targetName = rawTypeName(def->targetType);
    if (!match(TokenKind::LBrace)) {
        errorHere("E0223", "expected '{' after impl header");
        recoverMalformedDeclaration();
        popTypeParamScope(scopeSize);
        return def;
    }
    while (!atEnd() && !at(TokenKind::RBrace)) {
        const std::size_t before = pos_;
        parseImplMember(*def);
        if (pos_ == before) advance();
    }
    expect(TokenKind::RBrace, "'}' after impl body");
    popTypeParamScope(scopeSize);
    match(TokenKind::Semicolon);
    return def;
}

void Parser::parseImplMember(ImplDef& def) {
    const std::size_t before = pos_;
    if (match(TokenKind::Semicolon)) return;
    if (at(TokenKind::Struct) || at(TokenKind::Enum) ||
        at(TokenKind::Interface) || at(TokenKind::Impl)) {
        skipNestedDeclaration();
        return;
    }
    bool memberPublic = false;
    bool isMut = false;
    for (;;) {
        if (match(TokenKind::Public)) {
            memberPublic = true;
            continue;
        }
        if (at(TokenKind::Private)) {
            const Token tok = advance();
            errorAt(tok, "E0408", "'private' is not a valid impl member modifier");
            continue;
        }
        if (at(TokenKind::Mut)) {
            const Token tok = advance();
            if (isMut) {
                errorAt(tok, "E0408", "duplicate 'mut' modifier on impl member");
            }
            isMut = true;
            continue;
        }
        if (at(TokenKind::Export) || at(TokenKind::Extern) ||
            at(TokenKind::Static) || at(TokenKind::Unsafe)) {
            const Token tok = advance();
            errorAt(tok, "E0408", "'" + tok.text + "' is not a valid impl member modifier");
            if (tok.kind == TokenKind::Extern && at(TokenKind::LParen)) {
                int depth = 0;
                while (!atEnd()) {
                    if (at(TokenKind::LParen)) {
                        ++depth;
                        advance();
                    } else if (at(TokenKind::RParen)) {
                        advance();
                        if (--depth == 0) break;
                    } else {
                        advance();
                    }
                }
            }
            continue;
        }
        break;
    }
    if (at(TokenKind::Struct) || at(TokenKind::Enum) ||
        at(TokenKind::Interface) || at(TokenKind::Impl)) {
        skipNestedDeclaration();
        return;
    }
    if (atNestedConst()) {
        rejectNestedConst();
        return;
    }
    const MemberShape shape = scanMemberShape(tokens_, pos_);
    if (shape == MemberShape::FieldLike) {
        parseType();
        const Token fn = expect(TokenKind::Identifier, "member name");
        errorAt(fn, "E0408",
                "impl member '" + (fn.kind == TokenKind::Identifier ? fn.text : std::string("<error>")) +
                    "' must be a method, not a field");
        match(TokenKind::Semicolon);
        return;
    }
    if (shape == MemberShape::Invalid) {
        errorHere("E0408", "expected impl method declaration");
        while (!atEnd() && !at(TokenKind::Semicolon) && !at(TokenKind::RBrace) &&
               scanMemberShape(tokens_, pos_) != MemberShape::Method) {
            advance();
        }
        match(TokenKind::Semicolon);
        return;
    }
    const SourceLoc memberLoc = peek().loc;
    Type memberType = parseType();
    const Token fn = expect(TokenKind::Identifier, "method name");
    const std::string memberName = fn.kind == TokenKind::Identifier ? fn.text : "<error>";
    std::vector<TypeParam> ownTypeParams;
    if (at(TokenKind::Lt)) parseTypeParameterList(ownTypeParams);
    auto method = std::make_unique<Function>();
    method->isMethod = true;
    method->isPublic = memberPublic;
    method->mutatesReceiver = isMut;
    method->ownerName = def.targetName;
    method->interfaceName = def.interfaceName;
    method->loc = memberLoc;
    method->name = memberName;
    method->returnType = std::move(memberType);
    method->typeParams = std::move(ownTypeParams);
    applyTypeParams(method->returnType, method->typeParams);
    Param receiver;
    receiver.type = def.targetType;
    receiver.mode = isMut ? Mode::Ref : Mode::In;
    receiver.name = "this";
    receiver.loc = fn.loc;
    method->params.push_back(std::move(receiver));
    const std::size_t methodScopeSize = activeTypeParams_.size();
    pushTypeParamScope(method->typeParams);
    parseParameterList(*method);
    if (at(TokenKind::Arrow) || at(TokenKind::LBrace)) {
        parseFunctionBody(*method);
        match(TokenKind::Semicolon);
    } else {
        errorHere("E0223", "impl method '" + memberName + "' must have a body");
        match(TokenKind::Semicolon);
    }
    method->methodKind = MethodKind::InterfaceImpl;
    popTypeParamScope(methodScopeSize);
    def.methods.push_back(std::move(method));
    if (pos_ == before) advance();
}

void Parser::parseParameterList(Function& fn) {
    expect(TokenKind::LParen, "'(' after function name");
    if (!at(TokenKind::RParen) && !atEnd()) {
        for (;;) {
            Param p;
            p.loc = peek().loc;
            p.isMut = match(TokenKind::Mut);
            p.mode = parseMode();
            if (p.mode != Mode::Value && (p.isMut || match(TokenKind::Mut))) {
                diags_.error(p.loc, "E0611",
                             "'mut' is only valid on by-value parameters and cannot be combined with view declarations");
            }
            p.type = parseType();
            const Token pn = expect(TokenKind::Identifier, "parameter name");
            p.name = pn.kind == TokenKind::Identifier ? pn.text : "<error>";
            fn.params.push_back(std::move(p));
            if (match(TokenKind::Comma)) {
                if (at(TokenKind::RParen)) break;
                continue;
            }
            break;
        }
    }
    expect(TokenKind::RParen, "')' after parameter list");
}

void Parser::parseFunctionBody(Function& fn) {
    if (match(TokenKind::Arrow)) {
        auto ret = makeStmt(Stmt::Kind::Return, peek().loc);
        ret->expr = parseExpr();
        expect(TokenKind::Semicolon, "';' after expression-bodied function");
        auto block = makeStmt(Stmt::Kind::Block, fn.loc);
        block->stmts.push_back(std::move(ret));
        fn.body = std::move(block);
    } else {
        fn.body = parseBlock();
    }
}

bool Parser::atNestedConst() const {
    if (!at(TokenKind::Identifier) || peek().text != "const") return false;
    if (peek(1).kind == TokenKind::Identifier) return true;
    return peek(1).kind == TokenKind::LBracket && looksLikeTypedName(tokens_, pos_ + 1);
}

void Parser::skipConstRecovery() {
    int parens = 0;
    int brackets = 0;
    int braces = 0;
    while (!atEnd()) {
        const TokenKind k = peek().kind;
        if (parens == 0 && brackets == 0 && braces == 0 &&
            (k == TokenKind::Semicolon || k == TokenKind::RBrace)) {
            match(TokenKind::Semicolon);
            return;
        }
        if (k == TokenKind::LParen) ++parens;
        else if (k == TokenKind::RParen && parens > 0) --parens;
        else if (k == TokenKind::LBracket) ++brackets;
        else if (k == TokenKind::RBracket && brackets > 0) --brackets;
        else if (k == TokenKind::LBrace) ++braces;
        else if (k == TokenKind::RBrace && braces > 0) --braces;
        advance();
    }
}

void Parser::rejectNestedConst() {
    errorAt(peek(), "E0460", "'const' declarations must be top-level");
    skipConstRecovery();
}

std::unique_ptr<ConstDecl> Parser::parseConstantRest(bool isPublic, SourceLoc loc) {
    auto decl = std::make_unique<ConstDecl>();
    decl->isPublic = isPublic;
    decl->loc = loc;
    if (!at(TokenKind::Identifier) && !at(TokenKind::LBracket)) {
        errorHere("E0460", "constant declaration requires a type");
        skipConstRecovery();
        return decl;
    }
    decl->declaredType = parseType();
    if (!at(TokenKind::Identifier)) {
        errorHere("E0460", "constant declaration requires a name");
        skipConstRecovery();
        return decl;
    }
    decl->name = advance().text;
    if (!match(TokenKind::Eq)) {
        errorHere("E0460", "constant declaration requires an initializer");
        skipConstRecovery();
        return decl;
    }
    if (at(TokenKind::Semicolon) || at(TokenKind::RBrace) || atEnd()) {
        errorHere("E0460", "constant declaration requires an initializer expression");
        match(TokenKind::Semicolon);
        return decl;
    }
    decl->value = parseExpr();
    if (!match(TokenKind::Semicolon)) {
        errorHere("E0460", "expected ';' after constant declaration");
        skipConstRecovery();
    }
    return decl;
}

void Parser::skipOperatorDeclaration() {
    while (!atEnd()) {
        if (at(TokenKind::Semicolon)) {
            advance();
            return;
        }
        if (at(TokenKind::LBrace)) {
            int depth = 0;
            while (!atEnd()) {
                if (at(TokenKind::LBrace)) {
                    ++depth;
                    advance();
                } else if (at(TokenKind::RBrace)) {
                    advance();
                    if (--depth == 0) break;
                } else {
                    advance();
                }
            }
            match(TokenKind::Semicolon);
            return;
        }
        if (at(TokenKind::RBrace)) return;
        advance();
    }
}

std::unique_ptr<DelegateDef> Parser::parseDelegateRest(bool isPublic, SourceLoc loc) {
    auto decl = std::make_unique<DelegateDef>();
    decl->isPublic = isPublic;
    decl->loc = loc;
    if (at(TokenKind::Semicolon) || at(TokenKind::RBrace) || atEnd()) {
        errorHere("E0700", "delegate declaration requires a return type and name");
        skipConstRecovery();
        return decl;
    }
    decl->returnType = parseType();
    if (!at(TokenKind::Identifier)) {
        errorHere("E0700", "delegate declaration requires a name");
        skipConstRecovery();
        return decl;
    }
    decl->name = advance().text;
    if (at(TokenKind::Lt)) {
        parseTypeParameterList(decl->typeParams);
    }
    applyTypeParams(decl->returnType, decl->typeParams);
    if (!at(TokenKind::LParen)) {
        errorHere("E0700", "delegate '" + decl->name + "' requires a parameter list");
        skipConstRecovery();
        return decl;
    }
    Function params;
    const std::size_t scopeSize = activeTypeParams_.size();
    pushTypeParamScope(decl->typeParams);
    parseParameterList(params);
    popTypeParamScope(scopeSize);
    decl->params = std::move(params.params);
    if (at(TokenKind::Arrow) || at(TokenKind::LBrace)) {
        errorHere("E0700", "delegate '" + decl->name + "' cannot have a body");
        if (at(TokenKind::Arrow)) {
            advance();
            if (at(TokenKind::LBrace)) {
                parseBlock();
            } else {
                parseExpr();
            }
            match(TokenKind::Semicolon);
        } else {
            parseBlock();
            match(TokenKind::Semicolon);
        }
        return decl;
    }
    if (!match(TokenKind::Semicolon)) {
        errorHere("E0700", "expected ';' after delegate declaration");
        skipConstRecovery();
    }
    return decl;
}

std::unique_ptr<OperatorDef> Parser::parseOperatorRest(bool isPublic, SourceLoc loc) {
    auto decl = std::make_unique<OperatorDef>();
    decl->isPublic = isPublic;
    decl->loc = loc;
    decl->returnType = parseType();
    if (!at(TokenKind::Identifier) || peek().text != "operator") {
        errorHere("E0480", "operator declaration requires 'operator'");
        skipConstRecovery();
        return decl;
    }
    advance();
    if (!isOperatorSelectorToken(peek().kind)) {
        errorHere("E0480", "invalid operator selector");
        skipConstRecovery();
        return decl;
    }
    decl->op = advance().kind;
    if (at(TokenKind::Lt)) {
        parseTypeParameterList(decl->typeParams);
    }
    const std::size_t scopeSize = activeTypeParams_.size();
    pushTypeParamScope(decl->typeParams);
    Function params;
    params.loc = loc;
    parseParameterList(params);
    decl->params = std::move(params.params);
    if (at(TokenKind::Semicolon)) {
        errorHere("E0480", "operator declaration requires a body");
        advance();
        popTypeParamScope(scopeSize);
        return decl;
    }
    if (!at(TokenKind::Arrow) && !at(TokenKind::LBrace)) {
        errorHere("E0480", "operator declaration requires a body");
        popTypeParamScope(scopeSize);
        skipConstRecovery();
        return decl;
    }
    parseFunctionBody(params);
    decl->body = std::move(params.body);
    popTypeParamScope(scopeSize);
    return decl;
}

bool Parser::looksLikeFunctionLiteral() const {
    if (!at(TokenKind::LParen)) return false;
    TypeLookaheadState scan{tokens_, pos_, false};
    scan.advance();
    if (scan.at(TokenKind::RParen)) {
        scan.advance();
        return scan.at(TokenKind::Arrow);
    }
    for (;;) {
        if (scan.at(TokenKind::Mut) || scan.at(TokenKind::In) || scan.at(TokenKind::Ref)) {
            scan.advance();
        }
        if (!scanTypeLookahead(scan)) return false;
        if (!scan.at(TokenKind::Identifier)) return false;
        scan.advance();
        if (scan.at(TokenKind::Comma)) {
            scan.advance();
            if (scan.at(TokenKind::RParen)) return false;
            continue;
        }
        if (!scan.at(TokenKind::RParen)) return false;
        scan.advance();
        break;
    }
    return scan.at(TokenKind::Arrow);
}

std::unique_ptr<Expr> Parser::parseFunctionLiteral() {
    const SourceLoc loc = peek().loc;
    Function params;
    parseParameterList(params);
    auto e = makeExpr(Expr::Kind::FunctionLit, loc);
    e->params = std::move(params.params);
    if (!match(TokenKind::Arrow)) {
        errorHere("E0200", "expected '=>' after function literal parameters");
        return e;
    }
    if (at(TokenKind::LBrace)) {
        e->fnBody = parseBlock();
        return e;
    }
    const SourceLoc bodyLoc = peek().loc;
    if (at(TokenKind::Semicolon) || at(TokenKind::Comma) || at(TokenKind::RParen) ||
        at(TokenKind::RBrace) || atEnd()) {
        errorHere("E0201", "expected function literal body expression");
        e->fnBody = makeStmt(Stmt::Kind::Block, bodyLoc);
        return e;
    }
    auto ret = makeStmt(Stmt::Kind::Return, bodyLoc);
    ret->expr = parseExpr();
    auto block = makeStmt(Stmt::Kind::Block, bodyLoc);
    block->stmts.push_back(std::move(ret));
    e->fnBody = std::move(block);
    return e;
}

std::unique_ptr<Function> Parser::parseFunction(bool isPublic) {
    auto fn = std::make_unique<Function>();
    fn->isPublic = isPublic;
    fn->loc = peek().loc;
    fn->isUnsafe = match(TokenKind::Unsafe);
    const bool external = match(TokenKind::Extern);
    if (external) {
        expect(TokenKind::LParen, "'(' after 'extern'");
        fn->linuxLibrary = parseLibrary();
        expect(TokenKind::Comma, "',' between library filenames");
        fn->windowsLibrary = parseLibrary();
        expect(TokenKind::RParen, "')' after library filenames");
    }
    fn->returnType = parseType();
    const Token nameTok = expect(TokenKind::Identifier, "function name");
    fn->name = nameTok.kind == TokenKind::Identifier ? nameTok.text : "<error>";
    if (at(TokenKind::Lt)) parseTypeParameterList(fn->typeParams);
    applyTypeParams(fn->returnType, fn->typeParams);
    const std::size_t scopeSize = activeTypeParams_.size();
    pushTypeParamScope(fn->typeParams);
    parseParameterList(*fn);

    if (external) {
        expect(TokenKind::Semicolon, "';' after external declaration");
    } else {
        parseFunctionBody(*fn);
    }
    popTypeParamScope(scopeSize);
    return fn;
}

std::unique_ptr<Stmt> Parser::parseBlock() {
    auto block = makeStmt(Stmt::Kind::Block, peek().loc);
    if (!match(TokenKind::LBrace)) {
        errorHere("E0220", "expected '{'");
        return block;
    }
    while (!atEnd() && !at(TokenKind::RBrace)) {
        const std::size_t before = pos_;
        auto s = parseStatement();
        if (s) block->stmts.push_back(std::move(s));
        if (pos_ == before) advance();
    }
    if (!match(TokenKind::RBrace)) errorHere("E0221", "expected '}'");
    return block;
}

std::unique_ptr<Stmt> Parser::parseForInit() {
    if (at(TokenKind::Mut)) {
        advance();
        return parseVarDecl(true);
    }
    if (at(TokenKind::LBracket) && looksLikeTypedName(tokens_, pos_)) return parseVarDecl(false);
    if (at(TokenKind::Identifier) && looksLikeGenericVarDecl(tokens_, pos_)) {
        return parseVarDecl(false);
    }
    auto s = makeStmt(Stmt::Kind::ExprStmt, peek().loc);
    s->expr = parseExpr();
    expect(TokenKind::Semicolon, "';' after for initializer");
    return s;
}

std::unique_ptr<Stmt> Parser::parseVarDecl(bool isMut) {
    auto s = makeStmt(Stmt::Kind::VarDecl, peek().loc);
    s->isMut = isMut;
    s->declaredType = parseType();
    const Token n = expect(TokenKind::Identifier, "variable name");
    s->name = n.kind == TokenKind::Identifier ? n.text : "<error>";
    if (!match(TokenKind::Eq)) {
        expect(TokenKind::Eq, "'=' in variable declaration");
        if (at(TokenKind::Semicolon)) {
            advance();
            return s;
        }
        s->expr = parseExpr();
        expect(TokenKind::Semicolon, "';' after variable declaration");
        return s;
    }
    s->expr = parseExpr();
    expect(TokenKind::Semicolon, "';' after variable declaration");
    return s;
}

std::unique_ptr<Stmt> Parser::parseViewDecl(Mode mode) {
    const SourceLoc loc = pos_ > 0 ? tokens_[pos_ - 1].loc : peek().loc;
    auto s = makeStmt(Stmt::Kind::ViewDecl, loc);
    s->mode = mode;
    s->isMut = mode == Mode::Ref;
    if (at(TokenKind::Mut)) {
        const Token tok = advance();
        errorAt(tok, "E0611",
                "'mut' cannot be combined with 'in' or 'ref' view declarations");
    }
    s->declaredType = parseType();
    const Token n = expect(TokenKind::Identifier, "view name");
    s->name = n.kind == TokenKind::Identifier ? n.text : "<error>";
    expect(TokenKind::Eq, "'=' in view declaration");
    s->expr = parseExpr();
    expect(TokenKind::Semicolon, "';' after view declaration");
    return s;
}

void Parser::skipGuardToArrow() {
    int parens = 0;
    int brackets = 0;
    int braces = 0;
    while (!atEnd()) {
        const TokenKind kind = peek().kind;
        if ((kind == TokenKind::Arrow || kind == TokenKind::RBrace) && parens == 0 &&
            brackets == 0 && braces == 0)
            return;
        if (kind == TokenKind::LParen) ++parens;
        else if (kind == TokenKind::RParen && parens > 0) --parens;
        else if (kind == TokenKind::LBracket) ++brackets;
        else if (kind == TokenKind::RBracket && brackets > 0) --brackets;
        else if (kind == TokenKind::LBrace) ++braces;
        else if (kind == TokenKind::RBrace && braces > 0) --braces;
        advance();
    }
}

bool Parser::atPatternEnd() const {
    return atEnd() || at(TokenKind::Arrow) || at(TokenKind::If) || at(TokenKind::Comma) ||
           at(TokenKind::Pipe) || at(TokenKind::RParen) || at(TokenKind::RBrace);
}

void Parser::recoverMalformedPattern() {
    int depth = 0;
    while (!atEnd() && !at(TokenKind::Arrow) && !at(TokenKind::If)) {
        if (depth == 0 && atPatternEnd()) break;
        if (at(TokenKind::LParen) || at(TokenKind::LBrace)) ++depth;
        if (at(TokenKind::RParen) || at(TokenKind::RBrace)) --depth;
        advance();
    }
}

void Parser::parsePatternTypeAscription(Pattern& pattern) {
    advance();
    pattern.hasTypeAscription = true;
    pattern.ascriptionLoc = peek().loc;
    if (!at(TokenKind::Identifier) && !at(TokenKind::LBracket)) {
        errorHere("E0440", "expected type after ':' in match pattern");
        recoverMalformedPattern();
        return;
    }
    pattern.ascriptionType = parseType();
}

void Parser::parsePatternTypeArgs(Pattern& pattern) {
    pattern.hasExplicitTypeArgs = true;
    if (atTurbofish()) advance();
    parseTypeArgumentList(pattern.typeArgs);
    if (pattern.typeArgs.empty()) errorHere("E0440", "expected pattern type argument");
}

void Parser::parsePatternPayload(Pattern& pattern) {
    advance();
    pattern.hasBindingList = true;
    while (!at(TokenKind::RParen)) {
        auto child = std::make_unique<Pattern>(parsePattern());
        if (child->kind == Pattern::Kind::Binding) {
            PatternBinding binding;
            binding.name = child->name;
            binding.loc = child->loc;
            binding.isMutable = child->isMutable;
            binding.hasTypeAscription = child->hasTypeAscription;
            binding.ascriptionType = child->ascriptionType;
            binding.ascriptionLoc = child->ascriptionLoc;
            pattern.bindings.push_back(std::move(binding));
        }
        pattern.subpatterns.push_back(std::move(child));
        if (!match(TokenKind::Comma)) break;
    }
    if (pattern.bindings.size() != pattern.subpatterns.size()) pattern.bindings.clear();
    if (!match(TokenKind::RParen)) errorHere("E0440", "expected ')' after payload patterns");
}

void Parser::parsePatternStruct(Pattern& pattern) {
    advance();
    pattern.kind = Pattern::Kind::Struct;
    while (!at(TokenKind::RBrace)) {
        bool fieldIsMutable = false;
        Token modifierToken;
        if (at(TokenKind::Mut)) {
            modifierToken = advance();
            if (!at(TokenKind::Identifier)) {
                errorAt(modifierToken, "E0431", "unsupported modifier in match pattern");
                recoverMalformedPattern();
                while (match(TokenKind::Pipe)) recoverMalformedPattern();
                if (!match(TokenKind::Comma)) break;
                continue;
            }
            fieldIsMutable = true;
        } else if (!at(TokenKind::Identifier)) {
            if (at(TokenKind::In) || at(TokenKind::Ref))
                errorHere("E0431", "unsupported modifier in match pattern");
            else
                errorHere("E0440", "expected field name in struct pattern");
            recoverMalformedPattern();
            while (match(TokenKind::Pipe)) recoverMalformedPattern();
            if (!match(TokenKind::Comma)) break;
            continue;
        }
        PatternField field;
        field.loc = peek().loc;
        field.name = advance().text;
        if (fieldIsMutable && (field.name == "_" || at(TokenKind::Colon))) {
            errorAt(modifierToken, "E0431", "unsupported modifier in match pattern");
            if (at(TokenKind::Colon)) advance();
            recoverMalformedPattern();
            while (match(TokenKind::Pipe)) recoverMalformedPattern();
            if (!match(TokenKind::Comma)) break;
            continue;
        }
        if (match(TokenKind::Colon)) {
            field.pattern = std::make_unique<Pattern>(parsePattern());
        } else {
            field.shorthand = true;
            field.pattern = std::make_unique<Pattern>();
            field.pattern->kind = field.name == "_" ? Pattern::Kind::Wildcard : Pattern::Kind::Binding;
            field.pattern->loc = field.loc;
            field.pattern->name = field.name;
            field.pattern->isMutable = fieldIsMutable;
            if (!at(TokenKind::Comma) && !at(TokenKind::RBrace)) {
                errorHere("E0440", "expected ':', ',' or '}' after field name");
                recoverMalformedPattern();
            }
        }
        pattern.fields.push_back(std::move(field));
        while (match(TokenKind::Pipe)) recoverMalformedPattern();
        if (!match(TokenKind::Comma)) break;
    }
    if (!match(TokenKind::RBrace)) errorHere("E0440", "expected '}' after struct pattern");
}

Pattern Parser::parsePatternPrimary() {
    Pattern pattern;
    pattern.loc = peek().loc;
    const int errors = diags_.errorCount();
    const auto parseRangeEnd = [&]() -> bool {
        if (atPatternEnd()) {
            if (pattern.rangeInclusive) {
                errorHere("E0440", "'..=' range pattern requires an end bound");
                return false;
            }
            pattern.rangeOpenEnd = true;
            return true;
        }
        if (at(TokenKind::Minus)) {
            advance();
            if (at(TokenKind::Integer)) {
                const Token end = advance();
                pattern.rangeEndNegated = true;
                pattern.rangeEndValue = end.intValue;
                pattern.rangeEndOverflow = end.intOverflow;
                return true;
            }
            errorHere("E0440", "expected integer literal after '-' in range pattern");
            recoverMalformedPattern();
            return false;
        }
        if (at(TokenKind::Integer)) {
            const Token end = advance();
            pattern.rangeEndValue = end.intValue;
            pattern.rangeEndOverflow = end.intOverflow;
            return true;
        }
        if (at(TokenKind::Identifier)) {
            std::string path = advance().text;
            while (match(TokenKind::Dot)) {
                if (!at(TokenKind::Identifier)) {
                    errorHere("E0440", "expected identifier after '.' in range pattern endpoint");
                    recoverMalformedPattern();
                    return false;
                }
                path += "." + advance().text;
            }
            pattern.rangeEndPath = path;
            return true;
        }
        errorHere("E0440", "expected integer literal or constant after range operator");
        recoverMalformedPattern();
        return false;
    };
    if (at(TokenKind::DotDot) || at(TokenKind::DotDotEq)) {
        pattern.kind = Pattern::Kind::Literal;
        pattern.literalIsRange = true;
        pattern.rangeOpenStart = true;
        pattern.rangeInclusive = advance().kind == TokenKind::DotDotEq;
        if (atPatternEnd()) {
            errorHere("E0440", "range pattern requires at least one endpoint");
            pattern.malformed = true;
            return pattern;
        }
        parseRangeEnd();
        if (!atPatternEnd()) {
            errorHere("E0440", "unexpected token in match pattern");
            recoverMalformedPattern();
        }
        pattern.malformed = pattern.malformed || diags_.errorCount() != errors;
        return pattern;
    }
    if (at(TokenKind::Integer) || at(TokenKind::True) || at(TokenKind::False) || at(TokenKind::Minus) ||
        at(TokenKind::StringLiteral)) {
        pattern.kind = Pattern::Kind::Literal;
        if (at(TokenKind::StringLiteral)) {
            const Token lit = advance();
            pattern.literalIsString = true;
            pattern.literalText = lit.text;
        } else if (at(TokenKind::Minus)) {
            const Token minus = advance();
            pattern.loc = minus.loc;
            if (at(TokenKind::Integer)) {
                const Token lit = advance();
                pattern.literalNegated = true;
                pattern.literalValue = lit.intValue;
                pattern.literalOverflow = lit.intOverflow;
            } else {
                errorHere("E0440", "expected integer literal after '-' in match pattern");
                recoverMalformedPattern();
            }
        } else if (at(TokenKind::True) || at(TokenKind::False)) {
            const Token lit = advance();
            pattern.literalIsBool = true;
            pattern.literalValue = lit.kind == TokenKind::True ? 1 : 0;
        } else {
            const Token lit = advance();
            pattern.literalValue = lit.intValue;
            pattern.literalOverflow = lit.intOverflow;
        }
        if (at(TokenKind::DotDot) || at(TokenKind::DotDotEq)) {
            if (pattern.literalIsBool || pattern.literalIsString) {
                errorHere("E0440", "range pattern bounds must be integer literals");
                recoverMalformedPattern();
            } else {
                pattern.literalIsRange = true;
                pattern.rangeInclusive = advance().kind == TokenKind::DotDotEq;
                parseRangeEnd();
            }
        }
        if (!atPatternEnd()) {
            errorHere("E0440", "unexpected token in match pattern");
            recoverMalformedPattern();
        }
        pattern.malformed = diags_.errorCount() != errors;
        return pattern;
    }
    if (at(TokenKind::FloatLiteral)) {
        errorHere("E0440", "only integer, bool, and string literals are supported in match patterns");
        recoverMalformedPattern();
        pattern.malformed = diags_.errorCount() != errors;
        return pattern;
    }
    if (at(TokenKind::Mut)) {
        const Token mutToken = advance();
        if (!at(TokenKind::Identifier)) {
            errorAt(mutToken, "E0431", "unsupported modifier in match pattern");
            recoverMalformedPattern();
            pattern.malformed = diags_.errorCount() != errors;
            return pattern;
        }
        const Token id = advance();
        const bool simpleBinding =
            id.text != "_" && !at(TokenKind::Dot) && !at(TokenKind::LParen) &&
            !at(TokenKind::LBrace) && !at(TokenKind::Lt) && !atTurbofish() &&
            !at(TokenKind::DotDot) && !at(TokenKind::DotDotEq);
        if (!simpleBinding) {
            errorAt(mutToken, "E0431", "unsupported modifier in match pattern");
            recoverMalformedPattern();
            pattern.malformed = diags_.errorCount() != errors;
            return pattern;
        }
        pattern.kind = Pattern::Kind::Binding;
        pattern.name = id.text;
        pattern.isMutable = true;
        if (at(TokenKind::Colon)) parsePatternTypeAscription(pattern);
        if (!atPatternEnd()) {
            errorHere("E0440", at(TokenKind::Colon)
                ? "only bindings and wildcards accept type ascriptions"
                : "unexpected token in match pattern");
            recoverMalformedPattern();
        }
        pattern.malformed = diags_.errorCount() != errors;
        return pattern;
    }
    if (!at(TokenKind::Identifier)) {
        if (at(TokenKind::In) || at(TokenKind::Ref))
            errorHere("E0431", "unsupported modifier in match pattern");
        else
            errorHere("E0440", "expected match pattern");
        recoverMalformedPattern();
    } else {
        const Token id = advance();
        if (id.text == "_" ||
            (!at(TokenKind::Dot) && !at(TokenKind::LParen) && !at(TokenKind::LBrace) &&
             !at(TokenKind::Lt) && !atTurbofish() && !at(TokenKind::DotDot) &&
             !at(TokenKind::DotDotEq))) {
            pattern.kind = id.text == "_" ? Pattern::Kind::Wildcard : Pattern::Kind::Binding;
            pattern.name = id.text;
            if (at(TokenKind::Colon)) parsePatternTypeAscription(pattern);
        } else {
            pattern.path = id.text;
            while (match(TokenKind::Dot)) {
                if (!at(TokenKind::Identifier)) {
                    errorHere("E0440", "expected identifier after '.' in match pattern");
                    break;
                }
                pattern.path += "." + advance().text;
            }
            if (at(TokenKind::DotDot) || at(TokenKind::DotDotEq)) {
                pattern.kind = Pattern::Kind::Literal;
                pattern.literalIsRange = true;
                pattern.rangeStartPath = pattern.path;
                pattern.path.clear();
                pattern.rangeInclusive = advance().kind == TokenKind::DotDotEq;
                parseRangeEnd();
                if (!atPatternEnd()) {
                    errorHere("E0440", "unexpected token in match pattern");
                    recoverMalformedPattern();
                }
                pattern.malformed = diags_.errorCount() != errors;
                return pattern;
            }
            if (at(TokenKind::Lt) || atTurbofish()) {
                parsePatternTypeArgs(pattern);
                if (match(TokenKind::Dot)) {
                    if (at(TokenKind::Identifier)) pattern.path += "." + advance().text;
                    else errorHere("E0440", "expected variant name after '.'");
                    if (at(TokenKind::LBrace)) errorHere("E0440", "unexpected struct fields after variant");
                } else if (!at(TokenKind::LBrace)) {
                    errorHere("E0440", "expected variant or struct pattern after type arguments");
                }
            }
            if (at(TokenKind::LParen)) parsePatternPayload(pattern);
            else if (at(TokenKind::LBrace)) parsePatternStruct(pattern);
        }
        if (!atPatternEnd()) {
            errorHere("E0440", at(TokenKind::Colon)
                ? "only bindings and wildcards accept type ascriptions"
                : "unexpected token in match pattern");
            recoverMalformedPattern();
        }
    }
    pattern.malformed = diags_.errorCount() != errors;
    return pattern;
}

Pattern Parser::parsePattern() {
    Pattern first = parsePatternPrimary();
    if (!at(TokenKind::Pipe)) return first;
    Pattern pattern;
    pattern.kind = Pattern::Kind::Or;
    pattern.loc = first.loc;
    pattern.malformed = first.malformed;
    pattern.alternatives.push_back(std::make_unique<Pattern>(std::move(first)));
    while (match(TokenKind::Pipe)) {
        pattern.alternatives.push_back(std::make_unique<Pattern>(parsePatternPrimary()));
        pattern.malformed |= pattern.alternatives.back()->malformed;
    }
    return pattern;
}

void Parser::parsePatternList(std::vector<Pattern>& patterns, std::unique_ptr<Expr>& guard) {
    for (;;) {
        if (at(TokenKind::Arrow) || at(TokenKind::Comma) || at(TokenKind::RBrace) ||
            at(TokenKind::If) || atEnd()) {
            errorHere("E0200", "expected match pattern");
            break;
        }
        patterns.push_back(parsePattern());
        if (!match(TokenKind::Comma)) break;
        if (at(TokenKind::Arrow) || at(TokenKind::RBrace) || at(TokenKind::If) || atEnd()) {
            errorHere("E0200", "expected match pattern after ','");
            break;
        }
    }
    if (at(TokenKind::If)) {
        advance();
        if (at(TokenKind::Arrow) || at(TokenKind::Comma) || at(TokenKind::RBrace) || atEnd()) {
            errorHere("E0201", "expected expression after 'if' in match guard");
            skipGuardToArrow();
        } else {
            guard = parseExpr();
        }
    }
}

std::unique_ptr<Stmt> Parser::parseMatch() {
    const Token kw = advance();
    auto s = makeStmt(Stmt::Kind::Match, kw.loc);
    expect(TokenKind::LParen, "'(' after 'match'");
    s->expr = parseExpr();
    expect(TokenKind::RParen, "')' after match scrutinee");
    expect(TokenKind::LBrace, "'{' after match header");
    while (!atEnd() && !at(TokenKind::RBrace)) {
        const std::size_t before = pos_;
        MatchArm arm;
        arm.loc = peek().loc;
        bool expectArrow = true;
        if (match(TokenKind::Else)) {
            arm.isElse = true;
            if (at(TokenKind::If)) {
                errorAt(peek(), "E0434", "an 'else' arm cannot have a guard");
                skipGuardToArrow();
            }
        } else if (at(TokenKind::Arrow) || at(TokenKind::Comma)) {
            errorHere("E0200", "expected match pattern or 'else'");
            while (at(TokenKind::Comma)) advance();
            if (at(TokenKind::If)) {
                errorAt(peek(), "E0200", "expected match pattern before guard");
                skipGuardToArrow();
            }
        } else {
            parsePatternList(arm.patterns, arm.guard);
            if (arm.guard && !at(TokenKind::Arrow)) {
                errorHere("E0200", "expected '=>' after match guard");
                skipGuardToArrow();
                if (at(TokenKind::Arrow)) advance();
                expectArrow = false;
            }
        }
        if (expectArrow) expect(TokenKind::Arrow, "'=>' after match pattern");
        arm.body = parseStatement();
        s->arms.push_back(std::move(arm));
        if (pos_ == before) advance();
    }
    expect(TokenKind::RBrace, "'}' after match arms");
    return s;
}

std::unique_ptr<Stmt> Parser::parseStatement() {
    if (at(TokenKind::LBrace)) return parseBlock();
    if (match(TokenKind::Unsafe)) {
        auto block = parseBlock();
        block->unsafeBlock = true;
        return block;
    }

    if (atNestedConst()) {
        const SourceLoc loc = peek().loc;
        advance();
        auto s = makeStmt(Stmt::Kind::ConstDecl, loc);
        if (!at(TokenKind::Identifier) && !at(TokenKind::LBracket)) {
            errorHere("E0460", "constant declaration requires a type");
            skipConstRecovery();
            return s;
        }
        s->declaredType = parseType();
        const Token name = expect(TokenKind::Identifier, "constant name");
        s->name = name.kind == TokenKind::Identifier ? name.text : "<error>";
        if (!match(TokenKind::Eq)) {
            errorAt(peek(), "E0460", "local constant declaration requires '=' and an initializer");
            skipConstRecovery();
            return s;
        }
        if (at(TokenKind::Semicolon)) {
            errorAt(peek(), "E0460", "local constant declaration requires an initializer");
        } else {
            s->expr = parseExpr();
        }
        expect(TokenKind::Semicolon, "';' after local constant declaration");
        return s;
    }
    {
        std::size_t kwPos = 0;
        if (looksLikeOperatorDeclarationAt(tokens_, pos_, &kwPos)) {
            const SourceLoc loc = tokens_[kwPos].loc;
            errorAt(tokens_[kwPos], "E0480",
                    "operator declarations are only allowed at top level");
            skipOperatorDeclaration();
            return makeStmt(Stmt::Kind::Block, loc);
        }
    }
    if (at(TokenKind::If)) {
        const Token kw = advance();
        auto s = makeStmt(Stmt::Kind::If, kw.loc);
        expect(TokenKind::LParen, "'(' after 'if'");
        s->expr = parseExpr();
        expect(TokenKind::RParen, "')' after if condition");
        s->thenBranch = parseStatement();
        if (at(TokenKind::Else) && peek(1).kind != TokenKind::Arrow) {
            advance();
            s->elseBranch = parseStatement();
        }
        return s;
    }
    if (at(TokenKind::While)) {
        const Token kw = advance();
        auto s = makeStmt(Stmt::Kind::While, kw.loc);
        expect(TokenKind::LParen, "'(' after 'while'");
        s->expr = parseExpr();
        expect(TokenKind::RParen, "')' after while condition");
        s->thenBranch = parseStatement();
        return s;
    }
    if (at(TokenKind::Identifier) && peek().text == "do" && peek(1).kind == TokenKind::LBrace) {
        const Token kw = advance();
        auto s = makeStmt(Stmt::Kind::DoWhile, kw.loc);
        s->thenBranch = parseBlock();
        expect(TokenKind::While, "'while' after do block");
        expect(TokenKind::LParen, "'(' after 'while'");
        s->expr = parseExpr();
        expect(TokenKind::RParen, "')' after do-while condition");
        expect(TokenKind::Semicolon, "';' after do-while");
        return s;
    }
    if (at(TokenKind::Identifier) && peek().text == "for" && peek(1).kind == TokenKind::LParen) {
        const Token kw = advance();
        auto s = makeStmt(Stmt::Kind::For, kw.loc);
        expect(TokenKind::LParen, "'(' after 'for'");
        if (at(TokenKind::Semicolon)) advance();
        else s->forInit = parseForInit();
        if (!at(TokenKind::Semicolon)) s->expr = parseExpr();
        expect(TokenKind::Semicolon, "';' after for condition");
        if (!at(TokenKind::RParen)) {
            auto step = makeStmt(Stmt::Kind::ExprStmt, peek().loc);
            step->expr = parseExpr();
            s->forStep = std::move(step);
        }
        expect(TokenKind::RParen, "')' after for clauses");
        s->thenBranch = parseStatement();
        return s;
    }
    if (at(TokenKind::Break)) {
        auto s = makeStmt(Stmt::Kind::Break, advance().loc);
        expect(TokenKind::Semicolon, "';' after 'break'");
        return s;
    }
    if (at(TokenKind::Continue)) {
        auto s = makeStmt(Stmt::Kind::Continue, advance().loc);
        expect(TokenKind::Semicolon, "';' after 'continue'");
        return s;
    }
    if (at(TokenKind::Return)) {
        const Token kw = advance();
        auto s = makeStmt(Stmt::Kind::Return, kw.loc);
        if (!match(TokenKind::Semicolon)) {
            s->expr = parseExpr();
            expect(TokenKind::Semicolon, "';' after return");
        }
        return s;
    }
    if (at(TokenKind::In) || at(TokenKind::Ref)) {
        const Token modeTok = advance();
        return parseViewDecl(modeTok.kind == TokenKind::In ? Mode::In : Mode::Ref);
    }
    if (at(TokenKind::Mut)) {
        if (peek(1).kind == TokenKind::In || peek(1).kind == TokenKind::Ref) {
            const Token tok = advance();
            errorAt(tok, "E0611",
                    "'mut' cannot be combined with 'in' or 'ref' view declarations");
            const Token modeTok = advance();
            return parseViewDecl(modeTok.kind == TokenKind::In ? Mode::In : Mode::Ref);
        }
        advance();
        return parseVarDecl(true);
    }
    if (at(TokenKind::Match)) {
        return parseMatch();
    }
    if (at(TokenKind::Enum) || at(TokenKind::Struct) ||
        at(TokenKind::Interface) || at(TokenKind::Impl)) {
        const SourceLoc loc = peek().loc;
        skipNestedDeclaration();
        return makeStmt(Stmt::Kind::Block, loc);
    }
    if (at(TokenKind::LBracket) && looksLikeTypedName(tokens_, pos_)) return parseVarDecl(false);
    if (at(TokenKind::Identifier)) {
        if (peek().text == "drop" &&
            (peek(1).kind == TokenKind::Identifier || peek(1).kind == TokenKind::This) &&
            (peek(2).kind == TokenKind::Semicolon || peek(2).kind == TokenKind::Dot ||
             peek(2).kind == TokenKind::LBracket)) {
            auto s = makeStmt(Stmt::Kind::Drop, advance().loc);
            s->expr = parseUnary();
            expect(TokenKind::Semicolon, "';' after drop");
            return s;
        }
        if (looksLikeGenericVarDecl(tokens_, pos_)) return parseVarDecl(false);
    }

    auto s = makeStmt(Stmt::Kind::ExprStmt, peek().loc);
    s->expr = parseExpr();
    expect(TokenKind::Semicolon, "';' after expression");
    return s;
}

std::unique_ptr<Expr> Parser::parseExpr() { return parseAssignment(); }

std::unique_ptr<Expr> Parser::parseMatchExpr() {
    const Token kw = advance();
    auto e = makeExpr(Expr::Kind::Match, kw.loc);
    expect(TokenKind::LParen, "'(' after 'match'");
    e->a = parseExpr();
    expect(TokenKind::RParen, "')' after match scrutinee");
    expect(TokenKind::LBrace, "'{' after match header");
    while (!atEnd() && !at(TokenKind::RBrace)) {
        const std::size_t before = pos_;
        MatchExprArm arm;
        arm.loc = peek().loc;
        bool expectArrow = true;
        if (match(TokenKind::Else)) {
            arm.isElse = true;
            if (at(TokenKind::If)) {
                errorAt(peek(), "E0434", "an 'else' arm cannot have a guard");
                skipGuardToArrow();
            }
        } else if (at(TokenKind::Arrow) || at(TokenKind::Comma)) {
            errorHere("E0200", "expected match pattern or 'else'");
            while (at(TokenKind::Comma)) advance();
            if (at(TokenKind::If)) {
                errorAt(peek(), "E0200", "expected match pattern before guard");
                skipGuardToArrow();
            }
        } else {
            parsePatternList(arm.patterns, arm.guard);
            if (arm.guard && !at(TokenKind::Arrow)) {
                errorHere("E0200", "expected '=>' after match guard");
                skipGuardToArrow();
                if (at(TokenKind::Arrow)) advance();
                expectArrow = false;
            }
        }
        if (expectArrow) expect(TokenKind::Arrow, "'=>' after match pattern");
        if (at(TokenKind::LBrace)) {
            errorAt(peek(), "E0433", "match expression arm must be a value expression");
            int depth = 0;
            while (!atEnd()) {
                if (at(TokenKind::LBrace)) {
                    ++depth;
                    advance();
                } else if (at(TokenKind::RBrace)) {
                    advance();
                    if (--depth == 0) break;
                } else {
                    advance();
                }
            }
        } else if (at(TokenKind::Return) || at(TokenKind::Break) || at(TokenKind::Continue)) {
            errorAt(peek(), "E0433", "match expression arm must be a value expression");
            int parens = 0;
            int brackets = 0;
            int braces = 0;
            while (!atEnd()) {
                const TokenKind kind = peek().kind;
                if (parens == 0 && brackets == 0 && braces == 0 &&
                    (kind == TokenKind::Comma || kind == TokenKind::RBrace)) {
                    break;
                }
                if (kind == TokenKind::LParen) ++parens;
                else if (kind == TokenKind::RParen && parens > 0) --parens;
                else if (kind == TokenKind::LBracket) ++brackets;
                else if (kind == TokenKind::RBracket && brackets > 0) --brackets;
                else if (kind == TokenKind::LBrace) ++braces;
                else if (kind == TokenKind::RBrace && braces > 0) --braces;
                advance();
            }
        } else {
            arm.body = parseExpr();
        }
        e->matchArms.push_back(std::move(arm));
        if (match(TokenKind::Comma)) {
            if (at(TokenKind::RBrace)) break;
            continue;
        }
        if (at(TokenKind::RBrace)) break;
        errorHere("E0200", "expected ',' or '}' after match expression arm");
        int parens = 0;
        int brackets = 0;
        int braces = 0;
        while (!atEnd()) {
            const TokenKind kind = peek().kind;
            if (parens == 0 && brackets == 0 && braces == 0 &&
                (kind == TokenKind::Comma || kind == TokenKind::RBrace || kind == TokenKind::Else)) {
                break;
            }
            if (kind == TokenKind::LParen) ++parens;
            else if (kind == TokenKind::RParen && parens > 0) --parens;
            else if (kind == TokenKind::LBracket) ++brackets;
            else if (kind == TokenKind::RBracket && brackets > 0) --brackets;
            else if (kind == TokenKind::LBrace) ++braces;
            else if (kind == TokenKind::RBrace && braces > 0) --braces;
            advance();
        }
        if (match(TokenKind::Comma)) {
            if (at(TokenKind::RBrace)) break;
            continue;
        }
        if (at(TokenKind::RBrace)) break;
        if (at(TokenKind::Else)) {
            if (pos_ == before) advance();
            continue;
        }
        if (pos_ == before) advance();
    }
    expect(TokenKind::RBrace, "'}' after match arms");
    return e;
}

std::unique_ptr<Expr> Parser::parseAssignment() {
    auto lhs = parseTernary();
    if (isAssignOp(peek().kind)) {
        const Token op = advance();
        auto rhs = parseAssignment();
        auto e = makeExpr(Expr::Kind::Assign, op.loc);
        e->op = op.kind;
        e->a = std::move(lhs);
        e->b = std::move(rhs);
        return e;
    }
    return lhs;
}

std::unique_ptr<Expr> Parser::parseTernary() {
    auto cond = parseBinary(1);
    if (match(TokenKind::Question)) {
        auto thenExpr = parseExpr();
        expect(TokenKind::Colon, "':' in conditional expression");
        auto elseExpr = parseAssignment();
        auto e = makeExpr(Expr::Kind::Ternary, cond->loc);
        e->a = std::move(cond);
        e->b = std::move(thenExpr);
        e->c = std::move(elseExpr);
        return e;
    }
    return cond;
}

std::unique_ptr<Expr> Parser::parseBinary(int minPrec) {
    auto left = parseUnary();
    for (;;) {
        const int prec = binaryPrecedence(peek().kind);
        if (prec == 0 || prec < minPrec) break;
        const Token op = advance();
        auto right = parseBinary(prec + 1);
        auto e = makeExpr(Expr::Kind::Binary, op.loc);
        e->op = op.kind;
        e->a = std::move(left);
        e->b = std::move(right);
        left = std::move(e);
    }
    return left;
}

std::unique_ptr<Expr> Parser::parseUnary() {
    const TokenKind k = peek().kind;
    const bool propagate = k == TokenKind::Identifier && peek().text == "try" && startsTryOperand(peek(), peek(1));
    if (propagate && peek(1).kind != TokenKind::LParen) {
        const Token keyword = advance();
        auto e = makeExpr(Expr::Kind::Try, keyword.loc);
        e->a = parseUnary();
        return e;
    }
    if (k == TokenKind::Minus || k == TokenKind::Plus || k == TokenKind::Bang || k == TokenKind::Tilde) {
        const Token op = advance();
        auto operand = parseUnary();
        auto e = makeExpr(Expr::Kind::Unary, op.loc);
        e->op = op.kind;
        e->a = std::move(operand);
        return e;
    }
    auto operand = parsePrimary();
    const bool groupedTry = propagate && operand->kind == Expr::Kind::Call &&
        operand->args.size() == 1 && operand->args.front()->mode == Mode::Value;
    const auto loc = operand->loc;
    if (groupedTry) {
        auto inner = std::move(operand->args.front());
        operand = std::move(inner);
    }
    while (at(TokenKind::LBracket) || at(TokenKind::As) || at(TokenKind::Dot)) {
        const Token op = advance();
        if (op.kind == TokenKind::Dot) {
            if (!at(TokenKind::Identifier)) {
                errorHere("E0202", "expected field name after '.'");
                auto member = makeExpr(Expr::Kind::Member, op.loc);
                member->a = std::move(operand);
                operand = std::move(member);
                continue;
            }
            const Token nameTok = advance();
            bool explicitTypeArgs = false;
            std::vector<Type> typeArgs;
            if (atTurbofish()) {
                explicitTypeArgs = true;
                typeArgs = parseTurbofish();
            } else if (at(TokenKind::ColonColon)) {
                errorHere("E0200", "expected '<' after '::'");
                advance();
            }
            if (at(TokenKind::LParen)) {
                auto call = makeExpr(Expr::Kind::MethodCall, nameTok.loc);
                call->name = nameTok.text;
                call->a = std::move(operand);
                call->typeArgs = std::move(typeArgs);
                call->hasExplicitTypeArgs = explicitTypeArgs;
                parseArguments(*call);
                operand = std::move(call);
            } else {
                auto member = makeExpr(Expr::Kind::Member, nameTok.loc);
                member->name = nameTok.text;
                member->a = std::move(operand);
                member->typeArgs = std::move(typeArgs);
                member->hasExplicitTypeArgs = explicitTypeArgs;
                operand = std::move(member);
            }
        } else if (op.kind == TokenKind::LBracket) {
            auto index = makeExpr(Expr::Kind::Index, op.loc);
            index->a = std::move(operand);
            index->b = parseExpr();
            expect(TokenKind::RBracket, "']' after index");
            operand = std::move(index);
        } else {
            auto cast = makeExpr(Expr::Kind::Cast, op.loc);
            cast->a = std::move(operand);
            cast->castType = parseType();
            operand = std::move(cast);
        }
    }
    if (groupedTry) {
        auto e = makeExpr(Expr::Kind::Try, loc);
        e->a = std::move(operand);
        return e;
    }
    return operand;
}

void Parser::parseArguments(Expr& e) {
    expect(TokenKind::LParen, "'('");
    if (!at(TokenKind::RParen) && !atEnd()) {
        for (;;) {
            const Mode mode = parseMode();
            auto arg = parseExpr();
            arg->mode = mode;
            e.args.push_back(std::move(arg));
            if (match(TokenKind::Comma)) {
                if (at(TokenKind::RParen)) break;
                continue;
            }
            break;
        }
    }
    expect(TokenKind::RParen, "')' after arguments");
}

std::unique_ptr<Expr> Parser::parseCall(std::string name, SourceLoc loc) {
    auto e = makeExpr(Expr::Kind::Call, loc);
    e->name = std::move(name);
    parseArguments(*e);
    return e;
}

std::unique_ptr<Expr> Parser::parsePrimary() {
    if (at(TokenKind::Match)) return parseMatchExpr();
    if (at(TokenKind::LBracket)) {
        auto e = makeExpr(Expr::Kind::ArrayLit, advance().loc);
        if (match(TokenKind::RBracket)) return e;
        auto first = parseExpr();
        if (match(TokenKind::Semicolon)) {
            e->kind = Expr::Kind::ArrayRepeat;
            e->a = std::move(first);
            auto count = parseExpr();
            if (!match(TokenKind::RBracket)) {
                errorHere("E0200", "expected ']' after array repeat count");
                return e;
            }
            if (count) e->arrayCountExpr = std::shared_ptr<Expr>(count.release());
            return e;
        }
        e->args.push_back(std::move(first));
        while (match(TokenKind::Comma) && !at(TokenKind::RBracket)) e->args.push_back(parseExpr());
        expect(TokenKind::RBracket, "']' after array literal");
        return e;
    }
    if (at(TokenKind::FloatLiteral)) {
        const Token& tok = advance();
        auto e = makeExpr(Expr::Kind::FloatLit, tok.loc);
        e->name = tok.text;
        return e;
    }
    if (at(TokenKind::Integer)) {
        const Token tok = advance();
        auto e = makeExpr(Expr::Kind::IntLit, tok.loc);
        e->intValue = tok.intValue;
        e->intOverflow = tok.intOverflow;
        return e;
    }
    if (at(TokenKind::True) || at(TokenKind::False)) {
        const Token tok = advance();
        auto e = makeExpr(Expr::Kind::BoolLit, tok.loc);
        e->boolValue = tok.kind == TokenKind::True;
        return e;
    }
    if (at(TokenKind::This)) {
        const Token tok = advance();
        auto e = makeExpr(Expr::Kind::Var, tok.loc);
        e->name = "this";
        return e;
    }
    if (at(TokenKind::Identifier)) {
        const Token tok = advance();
        bool explicitTypeArgs = false;
        std::vector<Type> typeArgs;
        if (atTurbofish()) {
            explicitTypeArgs = true;
            typeArgs = parseTurbofish();
        } else if (at(TokenKind::ColonColon)) {
            errorHere("E0200", "expected '<' after '::'");
            advance();
        }
        if (at(TokenKind::LParen)) {
            auto call = parseCall(tok.text, tok.loc);
            call->typeArgs = std::move(typeArgs);
            call->hasExplicitTypeArgs = explicitTypeArgs;
            return call;
        }
        auto e = makeExpr(Expr::Kind::Var, tok.loc);
        e->name = tok.text;
        e->typeArgs = std::move(typeArgs);
        e->hasExplicitTypeArgs = explicitTypeArgs;
        return e;
    }
    if (at(TokenKind::StringLiteral)) {
        const Token tok = advance();
        auto e = makeExpr(Expr::Kind::StringLit, tok.loc);
        e->name = tok.text;
        return e;
    }
    if (at(TokenKind::LParen) && looksLikeFunctionLiteral()) {
        return parseFunctionLiteral();
    }
    if (match(TokenKind::LParen)) {
        auto e = parseExpr();
        expect(TokenKind::RParen, "')'");
        return e;
    }

    const SourceLoc loc = peek().loc;
    errorHere("E0201", "expected expression");
    if (!atEnd() && !at(TokenKind::Semicolon) && !at(TokenKind::RParen) && !at(TokenKind::RBrace) &&
        !at(TokenKind::Comma) && !at(TokenKind::Colon)) {
        advance();
    }
    return makeExpr(Expr::Kind::IntLit, loc);
}

Program Parser::parse() {
    Program program;
    while (!atEnd()) {
        const std::size_t before = pos_;
        if (match(TokenKind::Namespace)) {
            if (!program.namespaceName.empty()) errorHere("E0207", "duplicate namespace declaration");
            program.namespaceName = parseQualifiedName();
            expect(TokenKind::Semicolon, "';' after namespace declaration");
            continue;
        }
        if (match(TokenKind::Using)) {
            UsingDecl decl;
            decl.loc = peek().loc;
            decl.path = parseQualifiedName();
            if (match(TokenKind::As)) {
                if (at(TokenKind::Identifier)) {
                    decl.alias = advance().text;
                } else {
                    errorHere("E0473", "expected alias name after 'as'");
                    if (!at(TokenKind::Semicolon) && !atEnd()) advance();
                }
            }
            expect(TokenKind::Semicolon, "';' after using directive");
            program.usings.push_back(std::move(decl));
            continue;
        }

        bool isPublic = false;
        bool isExport = false;
        std::vector<Token> modifiers;
        for (;;) {
            if (at(TokenKind::Public) || at(TokenKind::Private) ||
                at(TokenKind::Export) || at(TokenKind::Static)) {
                const Token tok = advance();
                modifiers.push_back(tok);
                if (tok.kind == TokenKind::Public) isPublic = true;
                else if (tok.kind == TokenKind::Private) isPublic = false;
                else if (tok.kind == TokenKind::Export) isExport = true;
                continue;
            }
            break;
        }
        std::vector<Token> rejectedModifiers;
        std::size_t probe = pos_;
        while (probe < tokens_.size()) {
            if (tokens_[probe].kind == TokenKind::Unsafe) {
                rejectedModifiers.push_back(tokens_[probe]);
                ++probe;
                continue;
            }
            if (tokens_[probe].kind == TokenKind::Extern) {
                rejectedModifiers.push_back(tokens_[probe]);
                ++probe;
                if (probe < tokens_.size() && tokens_[probe].kind == TokenKind::LParen) {
                    int depth = 0;
                    while (probe < tokens_.size()) {
                        if (tokens_[probe].kind == TokenKind::LParen) {
                            ++depth;
                            ++probe;
                        } else if (tokens_[probe].kind == TokenKind::RParen) {
                            ++probe;
                            if (--depth == 0) break;
                        } else {
                            ++probe;
                        }
                    }
                }
                continue;
            }
            break;
        }
        if (probe < tokens_.size() &&
            (tokens_[probe].kind == TokenKind::Interface ||
             tokens_[probe].kind == TokenKind::Impl)) {
            for (const Token& tok : rejectedModifiers) {
                errorAt(tok, "E0223",
                        "'" + tok.text + "' is not valid on an interface or impl declaration");
            }
            while (pos_ < probe) advance();
        }

        std::size_t constProbe = pos_;
        std::vector<Token> constRejected;
        for (;;) {
            if (constProbe >= tokens_.size()) break;
            const TokenKind k = tokens_[constProbe].kind;
            if (k == TokenKind::Mut || k == TokenKind::Unsafe) {
                constRejected.push_back(tokens_[constProbe++]);
                continue;
            }
            if (k == TokenKind::Extern) {
                constRejected.push_back(tokens_[constProbe++]);
                if (constProbe < tokens_.size() && tokens_[constProbe].kind == TokenKind::LParen) {
                    int depth = 0;
                    while (constProbe < tokens_.size()) {
                        if (tokens_[constProbe].kind == TokenKind::LParen) {
                            ++depth;
                            ++constProbe;
                        } else if (tokens_[constProbe].kind == TokenKind::RParen) {
                            ++constProbe;
                            if (--depth == 0) break;
                        } else {
                            ++constProbe;
                        }
                    }
                }
                continue;
            }
            break;
        }
        if (constProbe < tokens_.size() && tokens_[constProbe].kind == TokenKind::Identifier &&
            tokens_[constProbe].text == "const") {
            for (const Token& tok : modifiers) {
                if (tok.kind == TokenKind::Export || tok.kind == TokenKind::Static) {
                    errorAt(tok, "E0460", "'" + tok.text + "' is not valid on a constant declaration");
                }
            }
            for (const Token& tok : constRejected) {
                errorAt(tok, "E0460", "'" + tok.text + "' is not valid on a constant declaration");
            }
            const SourceLoc constLoc = tokens_[constProbe].loc;
            while (pos_ < constProbe) advance();
            advance();
            auto decl = parseConstantRest(isPublic, constLoc);
            if (!decl->name.empty()) program.constants.push_back(std::move(decl));
            if (pos_ == before) advance();
            continue;
        }
        if (constProbe < tokens_.size() && tokens_[constProbe].kind == TokenKind::Identifier &&
            tokens_[constProbe].text == "delegate") {
            for (const Token& tok : modifiers) {
                if (tok.kind == TokenKind::Export || tok.kind == TokenKind::Static) {
                    errorAt(tok, "E0700", "'" + tok.text + "' is not valid on a delegate declaration");
                }
            }
            for (const Token& tok : constRejected) {
                errorAt(tok, "E0700", "'" + tok.text + "' is not valid on a delegate declaration");
            }
            const SourceLoc delLoc = tokens_[constProbe].loc;
            while (pos_ < constProbe) advance();
            advance();
            auto decl = parseDelegateRest(isPublic, delLoc);
            if (!decl->name.empty()) {
                if (!decl->typeParams.empty()) program.delegateTemplates.push_back(std::move(decl));
                else program.delegates.push_back(std::move(decl));
            }
            if (pos_ == before) advance();
            continue;
        }
        bool operatorDecl = false;
        SourceLoc operatorLoc;
        if (constProbe < tokens_.size()) {
            TypeLookaheadState typeScan{tokens_, constProbe, false};
            if (scanTypeLookahead(typeScan) && typeScan.pos < tokens_.size() &&
                tokens_[typeScan.pos].kind == TokenKind::Identifier &&
                tokens_[typeScan.pos].text == "operator") {
                const std::size_t afterKw = typeScan.pos + 1;
                if (afterKw < tokens_.size()) {
                    const TokenKind next = tokens_[afterKw].kind;
                    if (next != TokenKind::LParen && next != TokenKind::End &&
                        next != TokenKind::Semicolon &&
                        !(next == TokenKind::Lt &&
                          (afterKw + 1 >= tokens_.size() ||
                           tokens_[afterKw + 1].kind != TokenKind::LParen))) {
                        operatorDecl = true;
                        operatorLoc = tokens_[typeScan.pos].loc;
                    }
                }
            }
        }
        if (operatorDecl) {
            for (const Token& tok : modifiers) {
                if (tok.kind == TokenKind::Export || tok.kind == TokenKind::Static) {
                    errorAt(tok, "E0480", "'" + tok.text + "' is not valid on an operator declaration");
                }
            }
            for (const Token& tok : constRejected) {
                errorAt(tok, "E0480", "'" + tok.text + "' is not valid on an operator declaration");
            }
            while (pos_ < constProbe) advance();
            auto decl = parseOperatorRest(isPublic, operatorLoc);
            if (decl) program.operators.push_back(std::move(decl));
            if (pos_ == before) advance();
            continue;
        }
        if (at(TokenKind::Interface)) {
            for (const Token& tok : modifiers) {
                if (tok.kind == TokenKind::Export || tok.kind == TokenKind::Static) {
                    errorAt(tok, "E0223",
                            "'" + tok.text + "' is not valid on an interface declaration");
                }
            }
            program.interfaces.push_back(parseInterface(isPublic));
            if (pos_ == before) advance();
            continue;
        }
        if (at(TokenKind::Impl)) {
            for (const Token& tok : modifiers) {
                errorAt(tok, "E0223", "'" + tok.text + "' is not valid on an impl declaration");
            }
            program.impls.push_back(parseImpl());
            if (pos_ == before) advance();
            continue;
        }
        if (at(TokenKind::Enum)) {
            auto def = parseEnum(isPublic, program.functions);
            if (def->isGeneric()) program.enumTemplates.push_back(std::move(def));
            else program.enums.push_back(std::move(def));
            if (pos_ == before) advance();
            continue;
        }
        if (at(TokenKind::Struct)) {
            auto def = parseStruct(isPublic, program.functions);
            if (def->isGeneric()) program.structTemplates.push_back(std::move(def));
            else program.structs.push_back(std::move(def));
            if (pos_ == before) advance();
            continue;
        }

        auto fn = parseFunction(isPublic);
        fn->isExport = isExport;
        if (fn->isGeneric()) program.functionTemplates.push_back(std::move(fn));
        else program.functions.push_back(std::move(fn));
        if (pos_ == before) advance();
    }
    for (auto& decl : program.constants) {
        decl->namespaceName = program.namespaceName;
        decl->usings = program.usings;
    }
    for (auto& decl : program.delegates) {
        decl->namespaceName = program.namespaceName;
        decl->usings = program.usings;
    }
    for (auto& decl : program.delegateTemplates) {
        decl->namespaceName = program.namespaceName;
        decl->usings = program.usings;
    }
    for (auto& decl : program.operators) {
        decl->namespaceName = program.namespaceName;
        decl->usings = program.usings;
    }
    for (auto& def : program.structs) {
        def->namespaceName = program.namespaceName;
        def->usings = program.usings;
    }
    for (auto& def : program.enums) {
        def->namespaceName = program.namespaceName;
        def->usings = program.usings;
    }
    for (auto& fn : program.functions) {
        fn->namespaceName = program.namespaceName;
        fn->usings = program.usings;
    }
    for (auto& def : program.interfaces) {
        def->namespaceName = program.namespaceName;
        def->usings = program.usings;
        def->resolvedName = program.namespaceName.empty() ? def->name
                                                          : program.namespaceName + "." + def->name;
        for (auto& method : def->methods) {
            method->namespaceName = program.namespaceName;
            method->usings = program.usings;
            method->resolvedInterfaceName = def->resolvedName;
        }
    }
    for (auto& def : program.impls) {
        def->namespaceName = program.namespaceName;
        def->usings = program.usings;
        for (auto& method : def->methods) {
            method->namespaceName = program.namespaceName;
            method->usings = program.usings;
        }
    }
    for (std::size_t i = 0; i < program.structTemplates.size(); ++i) {
        auto& def = program.structTemplates[i];
        def->namespaceName = program.namespaceName;
        def->usings = program.usings;
        for (auto& method : def->methods) {
            method->namespaceName = program.namespaceName;
            method->usings = program.usings;
            method->ownerTemplateIndex = static_cast<int>(i);
        }
    }
    for (std::size_t i = 0; i < program.enumTemplates.size(); ++i) {
        auto& def = program.enumTemplates[i];
        def->namespaceName = program.namespaceName;
        def->usings = program.usings;
        for (auto& method : def->methods) {
            method->namespaceName = program.namespaceName;
            method->usings = program.usings;
            method->ownerTemplateIndex = static_cast<int>(i);
        }
    }
    for (auto& fn : program.functionTemplates) {
        fn->namespaceName = program.namespaceName;
        fn->usings = program.usings;
    }
    return program;
}

}
